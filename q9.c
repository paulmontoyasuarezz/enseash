#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CMD_SIZE           1024
#define PROMPT_SIZE        128
#define MSG_SIZE           (CMD_SIZE + 64)
#define INFO_SIZE          64
#define MAX_JOBS           16
#define BACKGROUND_CHAR    '&'
#define MAX_TOKENS         128
#define MAX_ARGS           64
#define MAX_CMDS           16
#define TOKEN_DELIMITERS   " \t"
#define PIPE_TOKEN         "|"
#define INPUT_TOKEN        "<"
#define OUTPUT_TOKEN       ">"
#define OUTPUT_FILE_MODE   0644
#define NO_FD              (-1)
#define EXIT_CMD_NOT_FOUND 127
#define MS_PER_S           1000L
#define NS_PER_MS          1000000L
#define WELCOME_MSG "Bienvenue dans le Shell ENSEA.\nPour quitter, tapez 'exit'.\n"
#define PROMPT_START "enseash "
#define PROMPT_END   "% "
#define EXIT_CMD    "exit"
#define BYE_MSG     "Bye bye...\n"

struct command {
    char *argv[MAX_ARGS];
    int argc;
    char *input_file;
    char *output_file;
};

struct pipeline {
    struct command cmds[MAX_CMDS];
    int count;
};

/* A background job: one pipeline started with '&' */
struct job {
    volatile sig_atomic_t active;
    volatile sig_atomic_t finished;
    int id;
    pid_t pids[MAX_CMDS];
    int process_count;
    volatile sig_atomic_t remaining;
    int status;
    struct timespec start;
    struct timespec end;
    char cmdline[CMD_SIZE];
};

struct last_result {
    int valid;
    int status;
    long duration_ms;
};

static struct job jobs[MAX_JOBS];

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

/* '|' starts a new command; '<' and '>' take the next token as file name */
static int parse_pipeline(char *tokens[], int token_count, struct pipeline *pipeline)
{
    memset(pipeline, 0, sizeof(*pipeline));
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
    sigset_t set;

    /* The signal mask survives exec: unblock SIGCHLD for the new program */
    sigemptyset(&set);
    sigaddset(&set, SIGCHLD);
    sigprocmask(SIG_UNBLOCK, &set, NULL);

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

/* Start every command, stdout of each one piped to stdin of the next */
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
        /* Child: becomes the command; the parent goes on below */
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

        if (previous_read_end != NO_FD) {
            close(previous_read_end);
        }
        /* Keep the read end for the next command; an unclosed write end blocks the reader */
        previous_read_end = has_next ? pipe_fds[0] : NO_FD;
        if (has_next) {
            close(pipe_fds[1]);
        }
    }
    if (previous_read_end != NO_FD) {
        close(previous_read_end);
    }
    return launched;
}

/* wait4 on each pid, so a background job is never reaped here */
static void run_foreground(const struct pipeline *pipeline, struct last_result *result)
{
    pid_t pids[MAX_CMDS];
    struct timespec start, end;
    int status = 0;

    /* Monotonic clock: not affected by changes of the system time */
    clock_gettime(CLOCK_MONOTONIC, &start);
    int launched = launch_pipeline(pipeline, pids);
    if (launched == 0) {
        return;
    }
    for (int i = 0; i < launched; i++) {
        int child_status = 0;

        if (wait4(pids[i], &child_status, 0, NULL) == -1) {
            perror("wait4");
        }
        if (i == launched - 1) {
            status = child_status;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    result->valid = 1;
    result->status = status;
    result->duration_ms = elapsed_ms(&start, &end);
}

static void set_sigchld_blocked(int blocked)
{
    sigset_t set;

    sigemptyset(&set);
    sigaddset(&set, SIGCHLD);
    sigprocmask(blocked ? SIG_BLOCK : SIG_UNBLOCK, &set, NULL);
}

/* Reap only background jobs, without blocking (WNOHANG) */
static void sigchld_handler(int signal_number)
{
    int saved_errno = errno;
    (void)signal_number;

    for (int j = 0; j < MAX_JOBS; j++) {
        struct job *job = &jobs[j];

        if (!job->active || job->finished) {
            continue;
        }
        for (int i = 0; i < job->process_count; i++) {
            int status;

            if (job->pids[i] == 0) {
                continue;
            }
            if (wait4(job->pids[i], &status, WNOHANG, NULL) > 0) {
                if (i == job->process_count - 1) {
                    job->status = status;
                }
                job->pids[i] = 0;
                job->remaining--;
            }
        }
        if (job->remaining == 0) {
            clock_gettime(CLOCK_MONOTONIC, &job->end);
            job->finished = 1;
        }
    }
    errno = saved_errno;
}

static void install_sigchld_handler(void)
{
    struct sigaction action;

    memset(&action, 0, sizeof(action));
    action.sa_handler = sigchld_handler;
    sigemptyset(&action.sa_mask);
    /* SA_RESTART: read() is restarted after the signal */
    action.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &action, NULL);
}

static void init_jobs(void)
{
    for (int j = 0; j < MAX_JOBS; j++) {
        jobs[j].id = j + 1;
    }
}

static struct job *find_free_job(void)
{
    for (int j = 0; j < MAX_JOBS; j++) {
        if (!jobs[j].active) {
            return &jobs[j];
        }
    }
    return NULL;
}

static int count_active_jobs(void)
{
    int count = 0;

    for (int j = 0; j < MAX_JOBS; j++) {
        if (jobs[j].active) {
            count++;
        }
    }
    return count;
}

/* SIGCHLD stays blocked until the job is registered, to avoid a race */
static void run_background(const struct pipeline *pipeline, const char *cmdline,
                           struct last_result *result)
{
    char msg[MSG_SIZE];
    pid_t pids[MAX_CMDS];

    set_sigchld_blocked(1);
    struct job *job = find_free_job();
    if (job == NULL) {
        set_sigchld_blocked(0);
        write_str(STDERR_FILENO, "enseash: too many background jobs\n");
        return;
    }
    clock_gettime(CLOCK_MONOTONIC, &job->start);
    int launched = launch_pipeline(pipeline, pids);
    if (launched > 0) {
        for (int i = 0; i < launched; i++) {
            job->pids[i] = pids[i];
        }
        job->process_count = launched;
        job->remaining = launched;
        job->status = 0;
        job->finished = 0;
        strncpy(job->cmdline, cmdline, CMD_SIZE - 1);
        job->cmdline[CMD_SIZE - 1] = '\0';
        job->active = 1;

        snprintf(msg, sizeof(msg), "[%d] %d\n", job->id, (int)pids[launched - 1]);
        write_str(STDOUT_FILENO, msg);
        result->valid = 0;
    }
    set_sigchld_blocked(0);
}

/* Print "[n]+ Ended" for finished jobs before the prompt */
static void report_finished_jobs(struct last_result *result)
{
    char msg[MSG_SIZE];

    set_sigchld_blocked(1);
    for (int j = 0; j < MAX_JOBS; j++) {
        struct job *job = &jobs[j];

        if (!job->active || !job->finished) {
            continue;
        }
        snprintf(msg, sizeof(msg), "[%d]+ Ended: %s &\n", job->id, job->cmdline);
        write_str(STDOUT_FILENO, msg);
        result->valid = 1;
        result->status = job->status;
        result->duration_ms = elapsed_ms(&job->start, &job->end);
        job->active = 0;
        job->finished = 0;
    }
    set_sigchld_blocked(0);
}

static void format_duration(char *buffer, size_t size, long duration_ms)
{
    if (duration_ms < MS_PER_S) {
        snprintf(buffer, size, "%ldms", duration_ms);
    } else {
        snprintf(buffer, size, "%ld.%03lds", duration_ms / MS_PER_S, duration_ms % MS_PER_S);
    }
}

/* Prompt shows the exit code or the signal of the last command */
static void build_prompt(char *prompt, size_t size, const struct last_result *result)
{
    char duration[INFO_SIZE];
    int jobs_running = count_active_jobs();
    int len = snprintf(prompt, size, "%s", PROMPT_START);

    if (result->valid) {
        format_duration(duration, sizeof(duration), result->duration_ms);
        if (WIFEXITED(result->status)) {
            len += snprintf(prompt + len, size - len, "[exit:%d|%s] ",
                            WEXITSTATUS(result->status), duration);
        } else if (WIFSIGNALED(result->status)) {
            len += snprintf(prompt + len, size - len, "[sign:%d|%s] ",
                            WTERMSIG(result->status), duration);
        }
    }
    if (jobs_running > 0) {
        len += snprintf(prompt + len, size - len, "[%d&] ", jobs_running);
    }
    snprintf(prompt + len, size - len, "%s", PROMPT_END);
}

/* Remove a final '&' and return 1 if there was one */
static int extract_background_flag(char *line)
{
    size_t len = strnlen(line, CMD_SIZE);

    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
    if (len == 0 || line[len - 1] != BACKGROUND_CHAR) {
        return 0;
    }
    line[--len] = '\0';
    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
    return 1;
}

int main(void)
{
    char line[CMD_SIZE];
    char cmdline[CMD_SIZE];
    char *tokens[MAX_TOKENS];
    char prompt[PROMPT_SIZE];
    struct pipeline pipeline;
    struct last_result result = {0, 0, 0};

    init_jobs();
    install_sigchld_handler();
    write_str(STDOUT_FILENO, WELCOME_MSG);
    while (1) {
        report_finished_jobs(&result);
        build_prompt(prompt, sizeof(prompt), &result);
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
        int background = extract_background_flag(line);
        strncpy(cmdline, line, CMD_SIZE - 1);
        cmdline[CMD_SIZE - 1] = '\0';

        int token_count = tokenize(line, tokens, MAX_TOKENS);
        if (token_count == 0) {
            continue;
        }
        if (same_token(tokens[0], EXIT_CMD)) {
            write_str(STDOUT_FILENO, BYE_MSG);
            break;
        }
        if (parse_pipeline(tokens, token_count, &pipeline) == -1) {
            continue;
        }
        if (background) {
            run_background(&pipeline, cmdline, &result);
        } else {
            run_foreground(&pipeline, &result);
        }
    }
    return EXIT_SUCCESS;
}
