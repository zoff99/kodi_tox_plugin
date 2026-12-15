/*
 * write_log() lives in koditox.c. Tests of the other files use this one, so
 * they do not need koditox.c and toxcore.
 */

#include "koditox_stream.h"

void write_log(const char *format, ...)
{
    (void)format;
}
