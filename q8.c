/*
 * enseash - Question 8
 * Pipes: "cmd1 | cmd2 | ..." on top of arguments and '<' / '>' redirections.
 */
#include <fcntl.h>
#include <stdio.h>      /* perror and snprintf only, never printf */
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
#define MAX_CMDS           16      /* commands in one pipeline */
#define TOKEN_DELIMITERS   " \t"
#define PIPE_TOKEN         "|"
#define INPUT_TOKEN        "<"
#define OUTPUT_TOKEN       ">"
#define OUTPUT_FILE_MODE   0644    /* rw-r--r-- for files created by '>' */
#define NO_FD              (-1)
#define EXIT_CMD_NOT_FOUND 127     /* same convention as bash */
#define MS_PER_S           1000L
#define NS_PER_MS          1000000L
#define WELCOME_MSG "Bienvenue dans le Shell ENSEA.\nPour quitter, tapez 'exit'.\n"
#define PROMPT      "enseash % "
#define EXIT_CMD    "exit"
#define BYE_MSG     "Bye bye...\n"

/* One command of a pipeline, with its own optional redirections */
struct command {
    char *argv[MAX_ARGS];   /* NULL-terminated, ready for execvp */
    int argc;
    char *input_file;       /* NULL when there is no '<' */
    char *output_file;      /* NULL when there is no '>' */
};

/* Commands separated by '|' */
struct pipeline {
    struct command cmds[MAX_CMDS];
    int count;
};

/* Write a null-terminated string to the given file descriptor */
static void write_str(int fd, const char *msg)
{
    if (write(fd, msg, strnlen(msg, MSG_SIZE)) == -1) {
        /* Nothing sensible can be done if the terminal is gone */
    }
}

/*
 * Read one line from stdin, byte by byte so that it also works when
 * several lines arrive at once (pipe, here-document).
 * The trailing newline is removed.
 * Returns the number of bytes consumed, 0 on end of file, -1 on error.
 */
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
    return (ssize_t)len;   /* 0 when Ctrl+D is pressed on an empty line */
}

/* Elapsed time between two instants, in milliseconds */
static long elapsed_ms(const struct timespec *start, const struct timespec *end)
{
    return (end->tv_sec - start->tv_sec) * MS_PER_S
         + (end->tv_nsec - start->tv_nsec) / NS_PER_MS;
}

/* String equality for null-terminated tokens */
static int same_token(const char *token, const char *reference)
{
    return strncmp(token, reference, CMD_SIZE) == 0;
}

/* Split the line into tokens separated by blanks (modifies the line) */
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

/* Print a syntax error and return -1 so callers can "return syntax_error(...)" */
static int syntax_error(const char *reason)
{
    write_str(STDERR_FILENO, "enseash: syntax error: ");
    write_str(STDERR_FILENO, reason);
    write_str(STDERR_FILENO, "\n");
    return -1;
}

/*
 * Build the pipeline from the tokens: '|' starts a new command,
 * '<' and '>' take the next token as file name.
 * Returns 0 on success, -1 on syntax error.
 */
static int parse_pipeline(char *tokens[], int token_count, struct pipeline *pipeline)
{
    memset(pipeline, 0, sizeof(*pipeline));   /* also NULL-terminates every argv */
    pipeline->count = 1;
    struct command *cmd = &pipeline->cmds[0];

    for (int i = 0; i < token_count; i++) {
        char *token = tokens[i];

        if (same_token(token, PIPE_TOKEN)) {
            if (cmd->argc == 0) {
                return syntax_error("empty command before '|'");
            }
            if (pipeline->count == MAX_CMDS) {
                return syntax_error("too many commands in the pipeline");
            }
            cmd = &pipeline->cmds[pipeline->count++];
        } else if (same_token(token, INPUT_TOKEN) || same_token(token, OUTPUT_TOKEN)) {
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

/* Replace target_fd by the given file (child side). Exits the child on failure. */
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

/* Child side: apply '<' / '>' then replace the process image. Never returns. */
static void exec_command(const struct command *cmd)
{
    if (cmd->input_file != NULL) {
        redirect_to_file(cmd->input_file, O_RDONLY, STDIN_FILENO);
    }
    if (cmd->output_file != NULL) {
        redirect_to_file(cmd->output_file, O_WRONLY | O_CREAT | O_TRUNC, STDOUT_FILENO);
    }
    execvp(cmd->argv[0], cmd->argv);
    perror(cmd->argv[0]);               /* only reached if exec failed */
    _exit(EXIT_CMD_NOT_FOUND);
}

/*
 * Start every command of the pipeline, stdout of each one connected to
 * stdin of the next one. Explicit '<' / '>' win over the pipe.
 * Stores the pids and returns how many processes were started.
 */
static int launch_pipeline(const struct pipeline *pipeline, pid_t pids[])
{
    int previous_read_end = NO_FD;
    int launched = 0;

    for (int i = 0; i < pipeline->count; i++) {
        int pipe_fds[2] = {NO_FD, NO_FD};
        int has_next = (i < pipeline->count - 1);

        if (has_next && pipe(pipe_fds) == -1) {
            perror("pipe");
            break;
        }
        pid_t pid = fork();
        if (pid == -1) {
            perror("fork");
            if (has_next) {
                close(pipe_fds[0]);
                close(pipe_fds[1]);
            }
            break;
        }
        if (pid == 0) {
            if (previous_read_end != NO_FD) {
                dup2(previous_read_end, STDIN_FILENO);
                close(previous_read_end);
            }
            if (has_next) {
                close(pipe_fds[0]);
                dup2(pipe_fds[1], STDOUT_FILENO);
                close(pipe_fds[1]);
            }
            exec_command(&pipeline->cmds[i]);
        }
        pids[launched++] = pid;

        /* Parent: keep only the read end the next command needs */
        if (previous_read_end != NO_FD) {
            close(previous_read_end);
        }
        previous_read_end = has_next ? pipe_fds[0] : NO_FD;
        if (has_next) {
            close(pipe_fds[1]);         /* otherwise the reader never gets EOF */
        }
    }
    if (previous_read_end != NO_FD) {
        close(previous_read_end);
    }
    return launched;
}

/*
 * Run the pipeline and wait for all its processes.
 * The status shown is the one of the last command, like in bash.
 * Returns 1 when something was run, 0 otherwise.
 */
static int run_pipeline(const struct pipeline *pipeline, int *status, long *duration_ms)
{
    pid_t pids[MAX_CMDS];
    struct timespec start, end;

    clock_gettime(CLOCK_MONOTONIC, &start);
    int launched = launch_pipeline(pipeline, pids);
    if (launched == 0) {
        return 0;
    }
    for (int i = 0; i < launched; i++) {
        int child_status = 0;

        if (waitpid(pids[i], &child_status, 0) == -1) {
            perror("waitpid");
        }
        if (i == launched - 1) {
            *status = child_status;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    *duration_ms = elapsed_ms(&start, &end);
    return 1;
}

/* Build the prompt: plain before the first command, then with status and duration */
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
    struct pipeline pipeline;
    int has_status = 0;
    int status = 0;
    long duration_ms = 0;

    write_str(STDOUT_FILENO, WELCOME_MSG);
    while (1) {
        build_prompt(prompt, sizeof(prompt), has_status, status, duration_ms);
        write_str(STDOUT_FILENO, prompt);
        ssize_t n = read_line(line, sizeof(line));

        if (n == 0) {                   /* Ctrl+D */
            write_str(STDOUT_FILENO, "\n" BYE_MSG);
            break;
        }
        if (n < 0) {
            perror("read");
            break;
        }
        int token_count = tokenize(line, tokens, MAX_TOKENS);
        if (token_count == 0) {
            continue;                   /* empty line: just show the prompt again */
        }
        if (same_token(tokens[0], EXIT_CMD)) {
            write_str(STDOUT_FILENO, BYE_MSG);
            break;
        }
        if (parse_pipeline(tokens, token_count, &pipeline) == -1) {
            continue;
        }
        has_status = run_pipeline(&pipeline, &status, &duration_ms);
    }
    return EXIT_SUCCESS;
}
