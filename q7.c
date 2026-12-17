#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CMD_SIZE           1024
#define PROMPT_SIZE        64
#define MSG_SIZE           256
#define MAX_TOKENS         128
#define MAX_ARGS           64
#define TOKEN_DELIMITERS   " \t"
#define INPUT_TOKEN        "<"
#define OUTPUT_TOKEN       ">"
#define OUTPUT_FILE_MODE   0644
#define EXIT_CMD_NOT_FOUND 127
#define MS_PER_S           1000L
#define NS_PER_MS          1000000L
#define WELCOME_MSG "Bienvenue dans le Shell ENSEA.\nPour quitter, tapez 'exit'.\n"
#define PROMPT      "enseash % "
#define EXIT_CMD    "exit"
#define BYE_MSG     "Bye bye...\n"

struct command {
    char *argv[MAX_ARGS];
    int argc;
    char *input_file;
    char *output_file;
};

/* Write a whole string with write(): printf is not allowed */
static void write_str(int fd, const char *msg)
{
    if (write(fd, msg, strnlen(msg, MSG_SIZE)) == -1) {
        /* Nothing to do if the terminal is gone */
    }
}

/* Read one line byte by byte; returns 0 on Ctrl+D (end of file) */
static ssize_t read_line(char *line, size_t size)
{
    size_t len = 0;
    char c;
    ssize_t n;

    while ((n = read(STDIN_FILENO, &c, 1)) == 1) {
        if (c == '\n') {
            line[len] = '\0';
            return (ssize_t)len + 1;
        }
        if (len < size - 1) {
            line[len++] = c;
        }
    }
    line[len] = '\0';
    if (n == -1) {
        return -1;
    }
    return (ssize_t)len;
}

/* Difference between two timespec values, in milliseconds */
static long elapsed_ms(const struct timespec *start, const struct timespec *end)
{
    return (end->tv_sec - start->tv_sec) * MS_PER_S
         + (end->tv_nsec - start->tv_nsec) / NS_PER_MS;
}

static int same_token(const char *token, const char *reference)
{
    return strncmp(token, reference, CMD_SIZE) == 0;
}

/* Split the line on blanks (strtok_r modifies the line) */
static int tokenize(char *line, char *tokens[], int max_tokens)
{
    int count = 0;
    char *saveptr = NULL;
    char *token = strtok_r(line, TOKEN_DELIMITERS, &saveptr);

    while (token != NULL && count < max_tokens) {
        tokens[count++] = token;
        token = strtok_r(NULL, TOKEN_DELIMITERS, &saveptr);
    }
    return count;
}

static int syntax_error(const char *reason)
{
    write_str(STDERR_FILENO, "enseash: syntax error: ");
    write_str(STDERR_FILENO, reason);
    write_str(STDERR_FILENO, "\n");
    return -1;
}

/* '<' and '>' take the next token as file name */
static int parse_command(char *tokens[], int token_count, struct command *cmd)
{
    memset(cmd, 0, sizeof(*cmd));

    for (int i = 0; i < token_count; i++) {
        char *token = tokens[i];

        if (same_token(token, INPUT_TOKEN) || same_token(token, OUTPUT_TOKEN)) {
            if (i + 1 >= token_count) {
                return syntax_error("missing file name after redirection");
            }
            if (same_token(token, INPUT_TOKEN)) {
                cmd->input_file = tokens[++i];
            } else {
                cmd->output_file = tokens[++i];
            }
        } else {
            if (cmd->argc >= MAX_ARGS - 1) {
                return syntax_error("too many arguments");
            }
            cmd->argv[cmd->argc++] = token;
        }
    }
    if (cmd->argc == 0) {
        return syntax_error("empty command");
    }
    return 0;
}

/* Child only: make target_fd point to the file */
static void redirect_to_file(const char *path, int flags, int target_fd)
{
    int fd = open(path, flags, OUTPUT_FILE_MODE);

    if (fd == -1) {
        perror(path);
        _exit(EXIT_FAILURE);
    }
    dup2(fd, target_fd);
    close(fd);
}

/* Runs in the child: apply the redirections, then exec */
static void exec_command(const struct command *cmd)
{
    if (cmd->input_file != NULL) {
        redirect_to_file(cmd->input_file, O_RDONLY, STDIN_FILENO);
    }
    if (cmd->output_file != NULL) {
        redirect_to_file(cmd->output_file, O_WRONLY | O_CREAT | O_TRUNC, STDOUT_FILENO);
    }
    execvp(cmd->argv[0], cmd->argv);
    perror(cmd->argv[0]);
    _exit(EXIT_CMD_NOT_FOUND);
}

static int run_command(const struct command *cmd, int *status, long *duration_ms)
{
    struct timespec start, end;

    /* Monotonic clock: not affected by changes of the system time */
    clock_gettime(CLOCK_MONOTONIC, &start);
    pid_t pid = fork();

    if (pid == -1) {
        perror("fork");
        return 0;
    }
    /* Child: becomes the command; the parent goes on below */
    if (pid == 0) {
        exec_command(cmd);
    }
    if (waitpid(pid, status, 0) == -1) {
        perror("waitpid");
        return 0;
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    *duration_ms = elapsed_ms(&start, &end);
    return 1;
}

/* Prompt shows the exit code or the signal of the last command */
static void build_prompt(char *prompt, size_t size, int has_status, int status,
                         long duration_ms)
{
    if (!has_status) {
        snprintf(prompt, size, "%s", PROMPT);
    } else if (WIFEXITED(status)) {
        snprintf(prompt, size, "enseash [exit:%d|%ldms] %% ",
                 WEXITSTATUS(status), duration_ms);
    } else if (WIFSIGNALED(status)) {
        snprintf(prompt, size, "enseash [sign:%d|%ldms] %% ",
                 WTERMSIG(status), duration_ms);
    } else {
        snprintf(prompt, size, "%s", PROMPT);
    }
}

int main(void)
{
    char line[CMD_SIZE];
    char *tokens[MAX_TOKENS];
    char prompt[PROMPT_SIZE];
    struct command cmd;
    int has_status = 0;
    int status = 0;
    long duration_ms = 0;

    write_str(STDOUT_FILENO, WELCOME_MSG);
    while (1) {
        build_prompt(prompt, sizeof(prompt), has_status, status, duration_ms);
        write_str(STDOUT_FILENO, prompt);
        ssize_t n = read_line(line, sizeof(line));

        /* read_line returns 0 on Ctrl+D */
        if (n == 0) {
            write_str(STDOUT_FILENO, "\n" BYE_MSG);
            break;
        }
        if (n < 0) {
            perror("read");
            break;
        }
        int token_count = tokenize(line, tokens, MAX_TOKENS);
        if (token_count == 0) {
            continue;
        }
        if (same_token(tokens[0], EXIT_CMD)) {
            write_str(STDOUT_FILENO, BYE_MSG);
            break;
        }
        if (parse_command(tokens, token_count, &cmd) == -1) {
            continue;
        }
        has_status = run_command(&cmd, &status, &duration_ms);
    }
    return EXIT_SUCCESS;
}
