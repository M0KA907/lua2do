#define _POSIX_C_SOURCE 200809L

#include "codegen.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { OK = 0, REJECTED = 1, FAILED = 2 };

typedef struct {
    const char *command, *input, *output;
    int json;
} Options;

static void json_string(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    fputc('"', stderr);
    for (; *p; ++p) {
        if (*p == '"' || *p == '\\') fprintf(stderr, "\\%c", *p);
        else if (*p < 32 || *p >= 127) fprintf(stderr, "\\u%04x", (unsigned)*p);
        else fputc(*p, stderr);
    }
    fputc('"', stderr);
}

static int report(const Options *options, int status, const char *code,
                  const char *message, const char *path, const L2Span *span)
{
    if (options->json) {
        fputs("{\"code\":", stderr);
        json_string(code);
        fputs(",\"message\":", stderr);
        json_string(message);
        if (span) {
            fprintf(stderr, ",\"span\":{\"begin\":%zu,\"end\":%zu,"
                    "\"line\":%zu,\"column\":%zu}}\n",
                    span->begin, span->end, span->line, span->column);
        } else fputs(",\"span\":null}\n", stderr);
    } else {
        const unsigned char *p = (const unsigned char *)(path ? path : "lua2do");
        for (; *p; ++p) {
            if (*p == '\\') fputs("\\\\", stderr);
            else if (*p < 32 || *p >= 127) fprintf(stderr, "\\x%02x", (unsigned)*p);
            else fputc(*p, stderr);
        }
        fputc(':', stderr);
        if (span) fprintf(stderr, "%zu:%zu:", span->line, span->column);
        fprintf(stderr, " %s: %s\n", code, message);
    }
    return status;
}

static int usage(const Options *options)
{
    return report(options, FAILED, "usage",
                  "usage: lua2do [--diagnostics=json] "
                  "{check INPUT | transpile INPUT -o OUTPUT | version}", NULL, NULL);
}

static int parse_options(Options *options, int argc, char *argv[])
{
    int i;
    for (i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--diagnostics=json") == 0) options->json = 1;
    for (i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--diagnostics=json") == 0) continue;
        if (strcmp(arg, "-o") == 0 && options->command &&
                 strcmp(options->command, "transpile") == 0) {
            if (options->output || ++i == argc || !argv[i][0] || argv[i][0] == '-')
                return 0;
            options->output = argv[i];
        } else if (!arg[0] || arg[0] == '-') return 0;
        else if (!options->command) options->command = arg;
        else if (!options->input) options->input = arg;
        else return 0;
    }
    if (!options->command) return 0;
    if (strcmp(options->command, "version") == 0) return !options->input;
    if (strcmp(options->command, "check") == 0) return options->input != NULL;
    return strcmp(options->command, "transpile") == 0 &&
           options->input && options->output;
}

static int source_failure(const Options *options, const L2Diagnostic *d)
{
    const char *code;
    switch (d->family) {
    case L2_LEXICAL: code = "lexical"; break;
    case L2_SYNTAX: code = "syntax"; break;
    case L2_UNSUPPORTED: code = "unsupported"; break;
    case L2_RESOURCE_LIMIT: code = "resource_limit"; break;
    case L2_UNBOUND_LOCAL: code = "unbound_local"; break;
    case L2_NUMERIC_OVERFLOW: code = "numeric_overflow"; break;
    default:
        return report(options, FAILED, "internal", d->message,
                      options->input, &d->span);
    }
    return report(options, REJECTED, code, d->message, options->input, &d->span);
}

static int io_failure(const Options *options, const char *path, int error)
{
    return report(options, FAILED, "io", strerror(error), path, NULL);
}

static int read_source(const Options *options, char *source, size_t *length,
                       struct stat *identity)
{
    int fd = open(options->input, O_RDONLY | O_NONBLOCK);
    int error;
    FILE *file;
    if (fd < 0) return io_failure(options, options->input, errno);
    if (fstat(fd, identity) < 0) {
        error = errno;
        close(fd);
        return io_failure(options, options->input, error);
    }
    if (!S_ISREG(identity->st_mode)) {
        close(fd);
        return report(options, FAILED, "io", "input must be a regular file",
                      options->input, NULL);
    }
    file = fdopen(fd, "rb");
    if (!file) {
        error = errno;
        close(fd);
        return io_failure(options, options->input, error);
    }
    *length = fread(source, 1, L2_SOURCE_MAX + 1, file);
    error = ferror(file) ? (errno ? errno : EIO) : 0;
    if (fclose(file) != 0 && !error) error = errno;
    return error ? io_failure(options, options->input, error) : OK;
}

static int write_output(const Options *options, const struct stat *input,
                        const char *buffer, size_t length)
{
    const char *path = options->output;
    const char *slash = strrchr(path, '/');
    size_t directory_length = slash ? (size_t)(slash - path) + 1 : 0;
    /* Choose a different basename length even if the directory folds case. */
    const char *suffix = strlen(path + directory_length) == sizeof ".lua2do-XXXXXX" - 1
                         ? ".lua2do-tmp-XXXXXX" : ".lua2do-XXXXXX";
    size_t suffix_size = strlen(suffix) + 1;
    struct stat output;
    char *temporary;
    FILE *file;
    int fd, error;

    if (lstat(path, &output) == 0) {
        if (!S_ISREG(output.st_mode))
            return report(options, FAILED, "io", "output must be a regular file",
                          path, NULL);
        if (output.st_dev == input->st_dev && output.st_ino == input->st_ino)
            return report(options, FAILED, "io", "input and output are the same file",
                          path, NULL);
        if (output.st_nlink > 1)
            return report(options, FAILED, "io", "output must have only one hard link",
                          path, NULL);
    } else if (errno != ENOENT) return io_failure(options, path, errno);

    if (slash && !slash[1]) return io_failure(options, path, EISDIR);
    temporary = malloc(directory_length + suffix_size);
    if (!temporary)
        return report(options, FAILED, "internal", "unable to allocate output path",
                      path, NULL);
    memcpy(temporary, path, directory_length);
    memcpy(temporary + directory_length, suffix, suffix_size);
    fd = mkstemp(temporary);
    if (fd < 0) {
        error = errno;
    } else {
        file = fdopen(fd, "wb");
        if (!file) {
            error = errno;
            close(fd);
        } else {
            error = fwrite(buffer, 1, length, file) == length ? 0 : (errno ? errno : EIO);
            if (!error && fflush(file) != 0) error = errno;
            if (fclose(file) != 0 && !error) error = errno;
            if (!error && rename(temporary, path) != 0) error = errno;
        }
        if (error) unlink(temporary);
    }
    free(temporary);
    return error ? io_failure(options, path, error) : OK;
}

static int compile_source(const Options *options, const char *source,
                          size_t length, const struct stat *identity)
{
    L2Frontend *frontend = malloc(sizeof *frontend);
    L2Normalized *normalized = malloc(sizeof *normalized);
    L2IR ir;
    L2Diagnostic diagnostic;
    char *buffer;
    size_t required;
    int status = OK;

    if (!frontend || !normalized) {
        free(frontend);
        free(normalized);
        return report(options, FAILED, "internal", "unable to allocate compiler workspace",
                      options->input, NULL);
    }
    l2_frontend_inspect(frontend, source, length);
    if (!frontend->usable) {
        diagnostic = frontend->diagnostic;
        status = REJECTED;
    } else {
        l2_normalize(normalized, frontend);
        if (!normalized->usable) {
            diagnostic = normalized->diagnostic;
            status = REJECTED;
        } else {
            l2_lower(&ir, frontend, normalized);
            if (!ir.usable) {
                diagnostic = ir.diagnostic;
                status = REJECTED;
            }
        }
    }
    free(normalized);
    free(frontend);
    if (status != OK) return source_failure(options, &diagnostic);
    if (!options->output) return OK;

    if (!l2_emit_c(&ir, NULL, 0, &required))
        return report(options, FAILED, "internal", "unable to measure generated C",
                      options->input, NULL);
    buffer = malloc(required);
    if (!buffer)
        return report(options, FAILED, "internal", "unable to allocate generated C",
                      options->input, NULL);
    if (l2_emit_c(&ir, buffer, required, NULL))
        status = write_output(options, identity, buffer, required - 1);
    else
        status = report(options, FAILED, "internal", "unable to emit generated C",
                        options->input, NULL);
    free(buffer);
    return status;
}

int main(int argc, char *argv[])
{
    Options options = {0};
    char source[L2_SOURCE_MAX + 1];
    struct stat identity;
    size_t length;
    int status;

    if (!parse_options(&options, argc, argv)) return usage(&options);
    /* Let stdio return EPIPE or EFBIG so the CLI can report and clean up. */
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR || signal(SIGXFSZ, SIG_IGN) == SIG_ERR)
        return io_failure(&options, NULL, errno);
    if (strcmp(options.command, "version") == 0) {
        if (puts("lua2do 0.1.0-dev") == EOF || fflush(stdout) == EOF)
            return io_failure(&options, NULL, errno);
        return OK;
    }
    status = read_source(&options, source, &length, &identity);
    if (status != OK) return status;
    return compile_source(&options, source, length, &identity);
}
