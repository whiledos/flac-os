/*
 * static - common types and status codes.
 *
 * STATUS plays the role of NTSTATUS: >= 0 is success, < 0 is failure.
 * The same numeric values are mirrored in the Rust crate (fat32rs/src/fat.rs).
 */
#ifndef STATIC_TYPES_H
#define STATIC_TYPES_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

#define STATIC_NAME         "static"      /* the kernel; the operating system is called FlacOS */
#define STATIC_VERSION_STR  "0.1.0"
#define STATIC_ARCH         "x86-64"

typedef int32_t STATUS;

#define ST_OK            0
#define ST_FAIL         (-1)
#define ST_NO_MEMORY    (-2)
#define ST_NOT_FOUND    (-3)
#define ST_EXISTS       (-4)
#define ST_INVALID      (-5)
#define ST_IO_ERROR     (-6)
#define ST_NOT_DIR      (-7)
#define ST_IS_DIR       (-8)
#define ST_NOT_EMPTY    (-9)
#define ST_NO_SPACE     (-10)
#define ST_UNSUPPORTED  (-11)
#define ST_END          (-12)
#define ST_NO_MEDIA     (-13)
#define ST_BAD_FS       (-14)

#define ST_SUCCESS(s)   ((s) >= 0)

#define PAGE_SIZE       4096ULL
#define ARRAY_SIZE(a)   (sizeof(a) / sizeof((a)[0]))
#define ALIGN_UP(x, a)  (((x) + ((a) - 1)) & ~((__typeof__(x))(a) - 1))
#define ALIGN_DOWN(x,a) ((x) & ~((__typeof__(x))(a) - 1))
#define NORETURN        __attribute__((noreturn))
#define PRINTF_FMT(a,b) __attribute__((format(printf, a, b)))

const char *StatusName(STATUS s);

#endif
