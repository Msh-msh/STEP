#include "abi.h"

#include <stdint.h>
#include <stdio.h>

static int put_byte(char value, FILE *stream) {
    (void)stream;
    *(volatile unsigned char *)(uintptr_t)STEP_CONSOLE_ADDRESS = (unsigned char)value;
    return 0;
}

static int read_eof(FILE *stream) {
    (void)stream;
    return _FDEV_EOF;
}

static FILE output = FDEV_SETUP_STREAM(put_byte, NULL, NULL, _FDEV_SETUP_WRITE);
static FILE input = FDEV_SETUP_STREAM(NULL, read_eof, NULL, _FDEV_SETUP_READ);
FILE *const stdout = &output;
FILE *const stderr = &output;
FILE *const stdin = &input;
