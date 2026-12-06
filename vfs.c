#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <errno.h>

#define BLOQUE_SIZE          1024
#define PUNTEROS_POR_BLOQUE  (BLOQUE_SIZE / sizeof(uint32_t))  //256 
#define NUM_INODOS           128
#define INODO_SIZE           64
#define NOMBRE_MAX           27
#define MAGIC                "VFS_INODE_ESCOM"
#define DIRECTOS             10
#define ENTRADAS_DIRECTORIO  64

// Empaquetado exacto para que sizeof() coincida con la spec
#pragma pack(push, 1)

typedef struct {
    char     firma[16];              // "VFS_INODE_ESCOM" + \0
    uint32_t tam_bloque;             // B = 1024
    uint32_t total_bloques;          // N 
    uint32_t total_inodos;           // I = 128
    uint32_t inodos_libres;
    uint32_t bloques_libres;
    uint32_t inicio_bitmap_inodos;
    uint32_t inicio_bitmap_datos;
    uint32_t inicio_tabla_inodos;
    uint32_t inicio_directorio;
    uint32_t inicio_datos;
    uint32_t bloques_bitmap_datos;
    uint32_t bloques_tabla_inodos;
    uint32_t bloques_directorio;
    uint32_t entradas_directorio;
    uint8_t  _pad[1024 - 16 - 14*4];  // relleno hasta 1024 B
} Superbloque;

typedef struct {
    uint8_t  ocupado;
    uint8_t  _pad1[3];
    uint32_t tam_bytes;
    uint32_t num_bloques;
    int64_t  fecha_creacion;
    uint32_t directos[DIRECTOS];
    uint32_t indirecto_simple;
    uint32_t indirecto_doble;
    uint8_t  _pad2[0]; // = 0
} Inodo;

typedef struct {
    char     nombre[NOMBRE_MAX + 1];   // 28 bytes
    uint32_t num_inodo;
    uint8_t  _pad[32 - 28 - 4];        // = 0
} EntradaDirectorio;

#pragma pack(pop)

typedef struct {
    FILE       *fp;
    Superbloque sb;
} Disco;

int      disco_abrir(Disco *d, const char *ruta, const char *modo);
void     disco_cerrar(Disco *d);
int      disco_leer_bytes(Disco *d, uint64_t offset, void *buf, size_t n);
int      disco_escribir_bytes(Disco *d, uint64_t offset, const void *buf, size_t n);
int      disco_leer_bloque(Disco *d, uint32_t bloque, void *buf);
int      disco_escribir_bloque(Disco *d, uint32_t bloque, const void *buf);

int      bitmap_get(Disco *d, uint32_t bloque_inicio, uint32_t idx);
int      bitmap_set(Disco *d, uint32_t bloque_inicio, uint32_t idx, int valor);
int      bitmap_buscar_libre(Disco *d, uint32_t bloque_inicio, uint32_t total);

uint64_t inodo_offset_d(Disco *d, uint32_t num);
int      inodo_leer(Disco *d, uint32_t num, Inodo *out);
int      inodo_escribir(Disco *d, uint32_t num, const Inodo *in);
int      inodo_asignar(Disco *d, uint32_t *num_out);
int      inodo_liberar(Disco *d, uint32_t num);

uint64_t dir_offset_d(Disco *d, uint32_t idx);
int      dir_tiene_espacio(Disco *d);
int      dir_buscar(Disco *d, const char *nombre, uint32_t *inodo_out);
int      dir_insertar(Disco *d, const char *nombre, uint32_t inodo);
int      dir_eliminar(Disco *d, const char *nombre);

int      asignar_bloque_datos(Disco *d, uint32_t *bloque_out);
void     liberar_bloque_datos(Disco *d, uint32_t bloque_real);
void     liberar_bloques_inodo(Disco *d, const Inodo *in, uint32_t max_bloques_datos);

int      copiar_rv(Disco *d, const char *origen_real, const char *nombre_virtual);
int      copiar_vr(Disco *d, const char *nombre_virtual, const char *destino_real);

int      cmd_formatear(int argc, char **argv);
int      cmd_copiar(int argc, char **argv);
int      cmd_borrar(int argc, char **argv);
int      cmd_listar(int argc, char **argv);

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
            "Uso:\n"
            "  %s formatear <disco> <MB>\n"
            "  %s copiar rv <disco> <origen_real> <nombre_virtual>\n"
            "  %s copiar vr <disco> <nombre_virtual> <destino_real>\n"
            "  %s borrar <disco> <nombre_virtual>\n"
            "  %s listar <disco>\n",
            argv[0], argv[0], argv[0], argv[0], argv[0]);
        return 1;
    }

    if      (strcmp(argv[1], "formatear") == 0) return cmd_formatear(argc, argv);
    else if (strcmp(argv[1], "copiar")    == 0) return cmd_copiar(argc, argv);
    else if (strcmp(argv[1], "borrar")    == 0) return cmd_borrar(argc, argv);
    else if (strcmp(argv[1], "listar")    == 0) return cmd_listar(argc, argv);
    else {
        fprintf(stderr, "Comando desconocido: %s\n", argv[1]);
        return 1;
    }
}

// Disco
int disco_abrir(Disco *d, const char *ruta, const char *modo) {
    d->fp = fopen(ruta, modo);
    if (!d->fp) { perror("fopen"); return -1; }
    if (strchr(modo, 'r') || strchr(modo, '+')) {
        if (disco_leer_bytes(d, 0, &d->sb, sizeof(Superbloque)) != 0) {
            fclose(d->fp); d->fp = NULL; return -1;
        }
        if (strncmp(d->sb.firma, MAGIC, strlen(MAGIC)) != 0) {
            fprintf(stderr, "Firma inválida. No es un disco VFS.\n");
            fclose(d->fp); d->fp = NULL; return -1;
        }
    }
    return 0;
}

void disco_cerrar(Disco *d) {
    if (d->fp) { fclose(d->fp); d->fp = NULL; }
}

int disco_leer_bytes(Disco *d, uint64_t offset, void *buf, size_t n) {
    if (fseeko(d->fp, (off_t)offset, SEEK_SET) != 0) return -1;
    if (fread(buf, 1, n, d->fp) != n) return -1;
    return 0;
}

int disco_escribir_bytes(Disco *d, uint64_t offset, const void *buf, size_t n) {
    if (fseeko(d->fp, (off_t)offset, SEEK_SET) != 0) return -1;
    if (fwrite(buf, 1, n, d->fp) != n) return -1;
    fflush(d->fp);
    return 0;
}

int disco_leer_bloque(Disco *d, uint32_t bloque, void *buf) {
    return disco_leer_bytes(d, (uint64_t)bloque * BLOQUE_SIZE, buf, BLOQUE_SIZE);
}

int disco_escribir_bloque(Disco *d, uint32_t bloque, const void *buf) {
    return disco_escribir_bytes(d, (uint64_t)bloque * BLOQUE_SIZE, buf, BLOQUE_SIZE);
}

// Bitmaps
int bitmap_get(Disco *d, uint32_t bloque_inicio, uint32_t idx) {
    uint32_t byte_idx = idx / 8;
    uint32_t bit_idx  = idx % 8;
    uint64_t offset   = (uint64_t)bloque_inicio * BLOQUE_SIZE + byte_idx;
    uint8_t  byte;
    if (disco_leer_bytes(d, offset, &byte, 1) != 0) return -1;
    return (byte >> bit_idx) & 1;
}

int bitmap_set(Disco *d, uint32_t bloque_inicio, uint32_t idx, int valor) {
    uint32_t byte_idx = idx / 8;
    uint32_t bit_idx  = idx % 8;
    uint64_t offset   = (uint64_t)bloque_inicio * BLOQUE_SIZE + byte_idx;
    uint8_t  byte;
    if (disco_leer_bytes(d, offset, &byte, 1) != 0) return -1;
    if (valor) byte |=  (uint8_t)(1u << bit_idx);
    else       byte &= (uint8_t)~(1u << bit_idx);
    return disco_escribir_bytes(d, offset, &byte, 1);
}

int bitmap_buscar_libre(Disco *d, uint32_t bloque_inicio, uint32_t total) {
    for (uint32_t i = 0; i < total; i++) {
        int v = bitmap_get(d, bloque_inicio, i);
        if (v == 0) return (int)i;
        if (v < 0)  return -1;
    }
    return -1;
}

// Inodos
uint64_t inodo_offset_d(Disco *d, uint32_t num) {
    return (uint64_t)d->sb.inicio_tabla_inodos * BLOQUE_SIZE + (uint64_t)num * INODO_SIZE;
}

int inodo_leer(Disco *d, uint32_t num, Inodo *out) {
    if (num >= d->sb.total_inodos) return -1;
    return disco_leer_bytes(d, inodo_offset_d(d, num), out, INODO_SIZE);
}

int inodo_escribir(Disco *d, uint32_t num, const Inodo *in) {
    if (num >= d->sb.total_inodos) return -1;
    return disco_escribir_bytes(d, inodo_offset_d(d, num), in, INODO_SIZE);
}

int inodo_asignar(Disco *d, uint32_t *num_out) {
    int idx = bitmap_buscar_libre(d, d->sb.inicio_bitmap_inodos, d->sb.total_inodos);
    if (idx < 0) return -1;
    if (bitmap_set(d, d->sb.inicio_bitmap_inodos, (uint32_t)idx, 1) != 0) return -1;
    Inodo in; memset(&in, 0, sizeof(in));
    in.ocupado = 1;
    in.fecha_creacion = (int64_t)time(NULL);
    if (inodo_escribir(d, (uint32_t)idx, &in) != 0) return -1;
    d->sb.inodos_libres--;
    disco_escribir_bytes(d, 0, &d->sb, sizeof(Superbloque));
    *num_out = (uint32_t)idx;
    return 0;
}

int inodo_liberar(Disco *d, uint32_t num) {
    if (bitmap_set(d, d->sb.inicio_bitmap_inodos, num, 0) != 0) return -1;
    Inodo in; memset(&in, 0, sizeof(in));
    if (inodo_escribir(d, num, &in) != 0) return -1;
    d->sb.inodos_libres++;
    return disco_escribir_bytes(d, 0, &d->sb, sizeof(Superbloque));
}

// Directorio 
uint64_t dir_offset_d(Disco *d, uint32_t idx) {
    return (uint64_t)d->sb.inicio_directorio * BLOQUE_SIZE + (uint64_t)idx * sizeof(EntradaDirectorio);
}

int dir_tiene_espacio(Disco *d) {
    EntradaDirectorio e;
    for (uint32_t i = 0; i < d->sb.entradas_directorio; i++) {
        if (disco_leer_bytes(d, dir_offset_d(d, i), &e, sizeof(e)) != 0) return 0;
        if (e.nombre[0] == '\0') return 1;
    }
    return 0;
}

int dir_buscar(Disco *d, const char *nombre, uint32_t *inodo_out) {
    EntradaDirectorio e;
    for (uint32_t i = 0; i < d->sb.entradas_directorio; i++) {
        if (disco_leer_bytes(d, dir_offset_d(d, i), &e, sizeof(e)) != 0) return -1;
        if (e.nombre[0] != '\0' && strncmp(e.nombre, nombre, NOMBRE_MAX) == 0) {
            *inodo_out = e.num_inodo;
            return 0;
        }
    }
    return -1;
}

int dir_insertar(Disco *d, const char *nombre, uint32_t inodo) {
    EntradaDirectorio e;
    for (uint32_t i = 0; i < d->sb.entradas_directorio; i++) {
        if (disco_leer_bytes(d, dir_offset_d(d, i), &e, sizeof(e)) != 0) return -1;
        if (e.nombre[0] == '\0') {
            memset(&e, 0, sizeof(e));
            strncpy(e.nombre, nombre, NOMBRE_MAX);
            e.nombre[NOMBRE_MAX] = '\0';
            e.num_inodo = inodo;
            return disco_escribir_bytes(d, dir_offset_d(d, i), &e, sizeof(e));
        }
    }
    return -1;
}

int dir_eliminar(Disco *d, const char *nombre) {
    EntradaDirectorio e;
    for (uint32_t i = 0; i < d->sb.entradas_directorio; i++) {
        if (disco_leer_bytes(d, dir_offset_d(d, i), &e, sizeof(e)) != 0) return -1;
        if (e.nombre[0] != '\0' && strncmp(e.nombre, nombre, NOMBRE_MAX) == 0) {
            memset(&e, 0, sizeof(e));
            return disco_escribir_bytes(d, dir_offset_d(d, i), &e, sizeof(e));
        }
    }
    return -1;
}

// Bloques de datos 
int asignar_bloque_datos(Disco *d, uint32_t *bloque_out) {
    if (d->sb.total_bloques <= d->sb.inicio_datos) return -1;
    int idx = bitmap_buscar_libre(d, d->sb.inicio_bitmap_datos,
                                  d->sb.total_bloques - d->sb.inicio_datos);
    if (idx < 0) return -1;
    uint32_t bloque_real = d->sb.inicio_datos + (uint32_t)idx;
    if (bitmap_set(d, d->sb.inicio_bitmap_datos, (uint32_t)idx, 1) != 0) return -1;
    d->sb.bloques_libres--;
    disco_escribir_bytes(d, 0, &d->sb, sizeof(Superbloque));
    *bloque_out = bloque_real;
    return 0;
}

void liberar_bloque_datos(Disco *d, uint32_t bloque_real) {
    if (bloque_real < d->sb.inicio_datos || bloque_real >= d->sb.total_bloques) return;
    uint32_t idx = bloque_real - d->sb.inicio_datos;
    bitmap_set(d, d->sb.inicio_bitmap_datos, idx, 0);
    d->sb.bloques_libres++;
    disco_escribir_bytes(d, 0, &d->sb, sizeof(Superbloque));
}

void liberar_bloques_inodo(Disco *d, const Inodo *in, uint32_t max_bloques_datos) {
    uint32_t liberados_datos = 0;

    for (int i = 0; i < DIRECTOS && liberados_datos < max_bloques_datos; i++, liberados_datos++) {
        if (in->directos[i] != 0) liberar_bloque_datos(d, in->directos[i]);
    }

    if (liberados_datos < max_bloques_datos && in->indirecto_simple != 0) {
        uint32_t punteros[PUNTEROS_POR_BLOQUE];
        if (disco_leer_bloque(d, in->indirecto_simple, punteros) == 0) {
            for (int i = 0; i < 256 && liberados_datos < max_bloques_datos; i++, liberados_datos++) {
                if (punteros[i] != 0) liberar_bloque_datos(d, punteros[i]);
            }
        }
        liberar_bloque_datos(d, in->indirecto_simple);
    }

    if (liberados_datos < max_bloques_datos && in->indirecto_doble != 0) {
        uint32_t n1[PUNTEROS_POR_BLOQUE];
        if (disco_leer_bloque(d, in->indirecto_doble, n1) == 0) {
            int idx = 0;
            while (liberados_datos < max_bloques_datos && idx < 256) {
                if (n1[idx] != 0) {
                    uint32_t n2[PUNTEROS_POR_BLOQUE];
                    if (disco_leer_bloque(d, n1[idx], n2) == 0) {
                        for (int i = 0; i < 256 && liberados_datos < max_bloques_datos; i++, liberados_datos++) {
                            if (n2[i] != 0) liberar_bloque_datos(d, n2[i]);
                        }
                    }
                    liberar_bloque_datos(d, n1[idx]);
                }
                idx++;
            }
        }
        liberar_bloque_datos(d, in->indirecto_doble);
    }
}

// Copiar rv / vr
int copiar_rv(Disco *d, const char *origen_real, const char *nombre_virtual) {
    if (strlen(nombre_virtual) > NOMBRE_MAX) {
        fprintf(stderr, "Nombre demasiado largo (máx %d)\n", NOMBRE_MAX); return -1;
    }
    uint32_t existe;
    if (dir_buscar(d, nombre_virtual, &existe) == 0) {
        fprintf(stderr, "Ya existe '%s' en el VFS\n", nombre_virtual); return -1;
    }
    if (!dir_tiene_espacio(d)) {
        fprintf(stderr, "El directorio raíz está lleno\n"); return -1;
    }
    if (d->sb.inodos_libres == 0) {
        fprintf(stderr, "No hay nodos-i libres\n"); return -1;
    }

    FILE *src = fopen(origen_real, "rb");
    if (!src) { perror("fopen origen"); return -1; }
    if (fseeko(src, 0, SEEK_END) != 0) { fclose(src); return -1; }
    off_t tam = ftello(src);
    if (fseeko(src, 0, SEEK_SET) != 0 || tam < 0) { fclose(src); return -1; }

    uint64_t cap_max = (10ULL + 256ULL + 256ULL * 256ULL) * BLOQUE_SIZE;
    if ((uint64_t)tam > cap_max) {
        fprintf(stderr, "Archivo excede la capacidad de un inodo (%.2f MB)\n",
                cap_max / (1024.0 * 1024.0));
        fclose(src); return -1;
    }

    uint32_t nb_datos = (tam == 0) ? 0 : (uint32_t)(((uint64_t)tam + BLOQUE_SIZE - 1) / BLOQUE_SIZE);
    uint32_t nb_ind_simple = (nb_datos > 10) ? 1 : 0;
    uint32_t nb_ind_doble = 0;
    if (nb_datos > 10 + 256) {
        uint32_t restantes = nb_datos - 10 - 256;
        uint32_t nivel2 = (restantes + 255) / 256;
        nb_ind_doble = 1 + nivel2;
    }
    uint32_t total_necesarios = nb_datos + nb_ind_simple + nb_ind_doble;
    if (total_necesarios > d->sb.bloques_libres) {
        fprintf(stderr, "Espacio insuficiente en disco virtual (necesita %u, hay %u)\n",
                total_necesarios, d->sb.bloques_libres);
        fclose(src); return -1;
    }

    uint32_t num_inodo;
    if (inodo_asignar(d, &num_inodo) != 0) { fclose(src); return -1; }
    Inodo in;
    if (inodo_leer(d, num_inodo, &in) != 0) {
        inodo_liberar(d, num_inodo); fclose(src); return -1;
    }

    uint8_t buf[BLOQUE_SIZE];
    uint32_t leidos = 0, escritos = 0;

    // Directos
    for (int i = 0; i < DIRECTOS && leidos < nb_datos; i++, leidos++) {
        uint32_t blk;
        if (asignar_bloque_datos(d, &blk) != 0) goto fail;
        in.directos[i] = blk;
        size_t n = fread(buf, 1, BLOQUE_SIZE, src);
        if (n < BLOQUE_SIZE) memset(buf + n, 0, BLOQUE_SIZE - n);
        if (disco_escribir_bloque(d, blk, buf) != 0) goto fail;
        escritos++;
    }

    // Indirecto simple
    if (leidos < nb_datos) {
        uint32_t blk_idx;
        if (asignar_bloque_datos(d, &blk_idx) != 0) goto fail;
        in.indirecto_simple = blk_idx;
        uint32_t punteros[PUNTEROS_POR_BLOQUE]; memset(punteros, 0, sizeof(punteros));
        for (int i = 0; i < 256 && leidos < nb_datos; i++, leidos++) {
            uint32_t blk;
            if (asignar_bloque_datos(d, &blk) != 0) goto fail;
            punteros[i] = blk;
            size_t n = fread(buf, 1, BLOQUE_SIZE, src);
            if (n < BLOQUE_SIZE) memset(buf + n, 0, BLOQUE_SIZE - n);
            if (disco_escribir_bloque(d, blk, buf) != 0) goto fail;
            escritos++;
        }
        if (disco_escribir_bloque(d, blk_idx, punteros) != 0) goto fail;
    }

    // Indirecto doble
    if (leidos < nb_datos) {
        uint32_t blk_n1;
        if (asignar_bloque_datos(d, &blk_n1) != 0) goto fail;
        in.indirecto_doble = blk_n1;
        uint32_t n1[PUNTEROS_POR_BLOQUE]; memset(n1, 0, sizeof(n1));
        int idx_n1 = 0;
        while (leidos < nb_datos && idx_n1 < 256) {
            uint32_t blk_n2;
            if (asignar_bloque_datos(d, &blk_n2) != 0) goto fail;
            n1[idx_n1++] = blk_n2;
            uint32_t n2[PUNTEROS_POR_BLOQUE]; memset(n2, 0, sizeof(n2));
            for (int i = 0; i < 256 && leidos < nb_datos; i++, leidos++) {
                uint32_t blk;
                if (asignar_bloque_datos(d, &blk) != 0) goto fail;
                n2[i] = blk;
                size_t n = fread(buf, 1, BLOQUE_SIZE, src);
                if (n < BLOQUE_SIZE) memset(buf + n, 0, BLOQUE_SIZE - n);
                if (disco_escribir_bloque(d, blk, buf) != 0) goto fail;
                escritos++;
            }
            if (disco_escribir_bloque(d, blk_n2, n2) != 0) goto fail;
        }
        if (disco_escribir_bloque(d, blk_n1, n1) != 0) goto fail;
    }

    fclose(src);
    in.tam_bytes   = (uint32_t)tam;
    in.num_bloques = escritos;
    if (inodo_escribir(d, num_inodo, &in) != 0 || dir_insertar(d, nombre_virtual, num_inodo) != 0) {
        liberar_bloques_inodo(d, &in, nb_datos);
        inodo_liberar(d, num_inodo);
        return -1;
    }
    return 0;

fail:
    fprintf(stderr, "Error asignando o escribiendo bloques; revirtiendo cambios...\n");
    fclose(src);
    liberar_bloques_inodo(d, &in, nb_datos);
    inodo_liberar(d, num_inodo);
    return -1;
}

int copiar_vr(Disco *d, const char *nombre_virtual, const char *destino_real) {
    uint32_t num_inodo;
    if (dir_buscar(d, nombre_virtual, &num_inodo) != 0) {
        fprintf(stderr, "No existe '%s' en el VFS\n", nombre_virtual); return -1;
    }
    Inodo in; inodo_leer(d, num_inodo, &in);

    FILE *dst = fopen(destino_real, "wb");
    if (!dst) { perror("fopen destino"); return -1; }

    uint8_t buf[BLOQUE_SIZE];
    uint32_t restantes_bytes = in.tam_bytes;
    uint32_t leidos = 0;
    uint32_t total_bloques = (in.tam_bytes + BLOQUE_SIZE - 1) / BLOQUE_SIZE;

    // Directos
    for (int i = 0; i < DIRECTOS && leidos < total_bloques; i++, leidos++) {
        disco_leer_bloque(d, in.directos[i], buf);
        size_t n = (restantes_bytes >= BLOQUE_SIZE) ? BLOQUE_SIZE : restantes_bytes;
        fwrite(buf, 1, n, dst);
        restantes_bytes -= (uint32_t)n;
    }
    // Indirecto simple
    if (leidos < total_bloques && in.indirecto_simple) {
        uint32_t punteros[PUNTEROS_POR_BLOQUE];
        disco_leer_bloque(d, in.indirecto_simple, punteros);
        for (int i = 0; i < 256 && leidos < total_bloques; i++, leidos++) {
            disco_leer_bloque(d, punteros[i], buf);
            size_t n = (restantes_bytes >= BLOQUE_SIZE) ? BLOQUE_SIZE : restantes_bytes;
            fwrite(buf, 1, n, dst);
            restantes_bytes -= (uint32_t)n;
        }
    }
    // Indirecto doble
    if (leidos < total_bloques && in.indirecto_doble) {
        uint32_t n1[PUNTEROS_POR_BLOQUE];
        disco_leer_bloque(d, in.indirecto_doble, n1);
        int idx = 0;
        while (leidos < total_bloques && idx < 256) {
            uint32_t n2[PUNTEROS_POR_BLOQUE];
            disco_leer_bloque(d, n1[idx++], n2);
            for (int i = 0; i < 256 && leidos < total_bloques; i++, leidos++) {
                disco_leer_bloque(d, n2[i], buf);
                size_t n = (restantes_bytes >= BLOQUE_SIZE) ? BLOQUE_SIZE : restantes_bytes;
                fwrite(buf, 1, n, dst);
                restantes_bytes -= (uint32_t)n;
            }
        }
    }
    fclose(dst);
    return 0;
}

//Comandos
int cmd_formatear(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "Uso: vfs formatear <disco> <MB>\n"); return 1; }
    const char *ruta = argv[2];
    long mb = atol(argv[3]);
    if (mb < 1) { fprintf(stderr, "Tamaño inválido\n"); return 1; }

    FILE *fp = fopen(ruta, "rb");
    if (fp) {
        fclose(fp);
        printf("El archivo %s ya existe. ¿Sobrescribir? (s/n): ", ruta);
        int c = getchar();
        if (c != 's' && c != 'S') { printf("Cancelado.\n"); return 1; }
    }
    fp = fopen(ruta, "wb");
    if (!fp) { perror("fopen"); return 1; }

    uint32_t total_bloques = (uint32_t)((uint64_t)mb * 1024ULL * 1024ULL / BLOQUE_SIZE);

    // Cálculo de regiones
    uint32_t bitmap_inodos_bloques = 1;
    uint32_t total_inodos = NUM_INODOS;
    uint32_t tabla_inodos_bloques = (total_inodos * INODO_SIZE + BLOQUE_SIZE - 1) / BLOQUE_SIZE;
    uint32_t entradas_dir = ENTRADAS_DIRECTORIO;
    uint32_t dir_bloques = (entradas_dir * (uint32_t)sizeof(EntradaDirectorio) + BLOQUE_SIZE - 1) / BLOQUE_SIZE;

    uint32_t inicio_bitmap_inodos = 1;
    uint32_t inicio_bitmap_datos  = inicio_bitmap_inodos + bitmap_inodos_bloques;

    // Estimación conservadora del bitmap de datos
    uint32_t bits_por_bloque = BLOQUE_SIZE * 8; // 8192 bits
    uint32_t bitmap_datos_bloques = (total_bloques + bits_por_bloque - 1) / bits_por_bloque;
    if (bitmap_datos_bloques == 0) bitmap_datos_bloques = 1;

    uint32_t inicio_tabla_inodos  = inicio_bitmap_datos + bitmap_datos_bloques;
    uint32_t inicio_directorio    = inicio_tabla_inodos + tabla_inodos_bloques;
    uint32_t inicio_datos         = inicio_directorio + dir_bloques;

    if (inicio_datos >= total_bloques) {
        fprintf(stderr, "Disco demasiado pequeño para las regiones de control\n");
        fclose(fp); remove(ruta); return 1;
    }

    Superbloque sb; memset(&sb, 0, sizeof(sb));
    memcpy(sb.firma, MAGIC, sizeof(MAGIC) - 1);
    sb.firma[sizeof(MAGIC) - 1] = '\0';
    sb.tam_bloque            = BLOQUE_SIZE;
    sb.total_bloques         = total_bloques;
    sb.total_inodos          = total_inodos;
    sb.inodos_libres         = total_inodos;
    sb.bloques_libres        = total_bloques - inicio_datos;
    sb.inicio_bitmap_inodos  = inicio_bitmap_inodos;
    sb.inicio_bitmap_datos   = inicio_bitmap_datos;
    sb.inicio_tabla_inodos   = inicio_tabla_inodos;
    sb.inicio_directorio     = inicio_directorio;
    sb.inicio_datos          = inicio_datos;
    sb.bloques_bitmap_datos  = bitmap_datos_bloques;
    sb.bloques_tabla_inodos  = tabla_inodos_bloques;
    sb.bloques_directorio    = dir_bloques;
    sb.entradas_directorio   = entradas_dir;

    // Escribir superbloque en offset 0
    fseeko(fp, 0, SEEK_SET);
    fwrite(&sb, sizeof(sb), 1, fp);

    // Rellenar el resto del archivo con ceros hasta el tamaño total
    off_t total = (off_t)total_bloques * BLOQUE_SIZE;
    fseeko(fp, 0, SEEK_END);
    off_t actual = ftello(fp);
    if (actual < total) {
        fseeko(fp, total - 1, SEEK_SET);
        fputc(0, fp);
    }
    fclose(fp);
    printf("Disco '%s' formateado: %ld MB, %u bloques, %u inodos\n",
           ruta, mb, total_bloques, total_inodos);
    return 0;
}

int cmd_copiar(int argc, char **argv) {
    if (argc < 6) { fprintf(stderr, "Uso: vfs copiar [rv|vr] <disco> <origen> <destino>\n"); return 1; }
    const char *modo = argv[2];
    Disco d;
    if (disco_abrir(&d, argv[3], "r+b") != 0) return 1;
    int rc;
    if (strcmp(modo, "rv") == 0)      rc = copiar_rv(&d, argv[4], argv[5]);
    else if (strcmp(modo, "vr") == 0) rc = copiar_vr(&d, argv[4], argv[5]);
    else { fprintf(stderr, "Modo inválido (rv|vr)\n"); rc = 1; }
    disco_cerrar(&d);
    return rc;
}

int cmd_borrar(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "Uso: vfs borrar <disco> <nombre>\n"); return 1; }
    Disco d;
    if (disco_abrir(&d, argv[2], "r+b") != 0) return 1;
    uint32_t num_inodo;
    if (dir_buscar(&d, argv[3], &num_inodo) != 0) {
        fprintf(stderr, "No existe '%s'\n", argv[3]);
        disco_cerrar(&d); return 1;
    }
    Inodo in; inodo_leer(&d, num_inodo, &in);
    uint32_t nb_datos = (in.tam_bytes + BLOQUE_SIZE - 1) / BLOQUE_SIZE;

    liberar_bloques_inodo(&d, &in, nb_datos);
    dir_eliminar(&d, argv[3]);
    inodo_liberar(&d, num_inodo);
    disco_cerrar(&d);
    printf("Archivo '%s' borrado\n", argv[3]);
    return 0;
}

int cmd_listar(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "Uso: vfs listar <disco>\n"); return 1; }
    Disco d;
    if (disco_abrir(&d, argv[2], "rb") != 0) return 1;

    printf("%-28s %-6s %-12s %-10s %-10s %s\n",
           "Nombre", "Inodo", "Tamaño", "Bloq.Datos", "Bloq.Ind", "Fecha");
    printf("--------------------------------------------------------------------------------\n");

    EntradaDirectorio e;
    for (uint32_t i = 0; i < d.sb.entradas_directorio; i++) {
        uint64_t off = (uint64_t)d.sb.inicio_directorio * BLOQUE_SIZE + (uint64_t)i * sizeof(EntradaDirectorio);
        disco_leer_bytes(&d, off, &e, sizeof(e));
        if (e.nombre[0] == '\0') continue;
        Inodo in; inodo_leer(&d, e.num_inodo, &in);
        uint32_t nb_datos = (in.tam_bytes + BLOQUE_SIZE - 1) / BLOQUE_SIZE;
        uint32_t nb_ind = 0;
        if (nb_datos > 10) nb_ind++;
        if (nb_datos > 10 + 256) {
            uint32_t rest = nb_datos - 10 - 256;
            nb_ind += 1 + (rest + 255) / 256;
        }
        char fecha[32];
        time_t t = (time_t)in.fecha_creacion;
        struct tm *tm_info = localtime(&t);
        if (tm_info) strftime(fecha, sizeof(fecha), "%Y-%m-%d %H:%M:%S", tm_info);
        else         strcpy(fecha, "?");
        printf("%-28s %-6u %-12u %-10u %-10u %s\n",
               e.nombre, e.num_inodo, in.tam_bytes, nb_datos, nb_ind, fecha);
    }

    printf("\n   Resumen  \n");
    printf("Nodos-i libres: %u/%u\n", d.sb.inodos_libres, d.sb.total_inodos);
    printf("Bloques libres: %u/%u\n", d.sb.bloques_libres, d.sb.total_bloques);
    printf("Espacio disponible: %llu bytes (%.2f KB)\n",
           (unsigned long long)d.sb.bloques_libres * BLOQUE_SIZE,
           (double)d.sb.bloques_libres * BLOQUE_SIZE / 1024.0);
    disco_cerrar(&d);
    return 0;
}
