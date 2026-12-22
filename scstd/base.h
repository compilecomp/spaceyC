#ifndef SCSTD_BASE_H
#define SCSTD_BASE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef uint64_t SC_U64;
typedef int64_t  SC_I64;
typedef uint32_t SC_U32;
typedef int32_t  SC_I32;
typedef uint16_t SC_U16;
typedef uint8_t  SC_U8;

typedef struct {
    const char *data;
    size_t length;
} SC_String;

typedef struct {
    const void *data;
    size_t length;
} SC_Bytes;

typedef enum {
    SC_OK,
    SC_ERROR,
    SC_OUT_OF_MEMORY,
    SC_OVERFLOW,
    SC_INVALID_ARGUMENT,
    SC_IO_ERROR,
    SC_LIMIT_EXCEEDED
} SC_Status;

#endif
