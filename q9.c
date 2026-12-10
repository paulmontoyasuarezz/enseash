/*
 * enseash - Question 9 (final version)
 * Background execution with a trailing '&', on top of arguments,
 * '<' / '>' redirections and pipes.
 *
 * Background jobs are reaped by a SIGCHLD handler that only waits for
 * their own pids (wait4 with WNOHANG), so the end time is recorded when
 * the job really ends, and a foreground wait4(pid) can never steal a
 * background child (and vice versa).
 */
#define _DEFAULT_SOURCE  /* wait4 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>      /* perror and snprintf only, never printf */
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
#define MAX_JOBS           16      /* background jobs at the same time */
#define BACKGROUND_CHAR    '&'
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
#define PROMPT_START "enseash "
#define PROMPT_END   "% "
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

/* A background job: one pipeline started with '&' */
struct job {
    volatile sig_atomic_t active;    /* slot in use */
    volatile sig_atomic_t finished;  /* every process reaped, not yet reported */
    int id;                          /* number shown as [id] */
    pid_t pids[MAX_CMDS];            /* 0 once reaped */
    int process_count;
    volatile sig_atomic_t remaining; /* processes still running */
    int status;                      /* status of the last command */
    struct timespec start;
    struct timespec end;
    char cmdline[CMD_SIZE];
};

/* Result shown in the prompt */
struct last_result {
    int valid;
    int status;
    long duration_ms;
};

static struct job jobs[MAX_JOBS];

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
    sigset_t set;

    /* The mask survives exec: never give a blocked SIGCHLD to the new program */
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
 * Run the pipeline in the foreground and wait for all its processes with
 * wait4(pid): only these pids are waited for, never a background job.
 * The status shown is the one of the last command, like in bash.
 */
static void run_foreground(const struct pipeline *pipeline, struct last_result *result)
{
    pid_t pids[MAX_CMDS];
    struct timespec start, end;
    int status = 0;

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

/* Block or unblock SIGCHLD while the main loop reads or changes the job table */
static void set_sigchld_blocked(int blocked)
{
    sigset_t set;

    sigemptyset(&set);
    sigaddset(&set, SIGCHLD);
    sigprocmask(blocked ? SIG_BLOCK : SIG_UNBLOCK, &set, NULL);
}

/*
 * SIGCHLD handler: non-blocking wait4 on the pids of background jobs only.
 * A job is finished when all the processes of its pipeline are reaped.
 */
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
                continue;               /* already reaped */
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
    action.sa_flags = SA_RESTART | SA_NOCLDSTOP;  /* read() is restarted, stops ignored */
    sigaction(SIGCHLD, &action, NULL);
}

/* Give every slot its job number */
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

/*
 * Start the pipeline in the background and register it as a job.
 * SIGCHLD stays blocked until the job is registered, so a very short
 * command cannot end before the handler knows its pids.
 */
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
        result->valid = 0;              /* the prompt now shows [n&] */
    }
    set_sigchld_blocked(0);
}

/* Announce the jobs that ended since the last prompt; the prompt then shows their status */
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

/* Format a duration: milliseconds below one second, seconds above */
static void format_duration(char *buffer, size_t size, long duration_ms)
{
    if (duration_ms < MS_PER_S) {
        snprintf(buffer, size, "%ldms", duration_ms);
    } else {
        snprintf(buffer, size, "%ld.%03lds", duration_ms / MS_PER_S, duration_ms % MS_PER_S);
    }
}

/*
 * Build the prompt, e.g. "enseash % ", "enseash [exit:0|10ms] % ",
 * "enseash [1&] % " or "enseash [sign:9|5ms] [2&] % ".
 */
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

/*
 * Remove trailing blanks, then a final '&' if there is one
 * ("sleep 10 &" and "sleep 10&" both work).
 * Returns 1 if the command must run in the background.
 */
static int extract_background_flag(char *line)
{
    size_t len = strnlen(line, CMD_SIZE);

    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';                /* blanks after the command */
    }
    if (len == 0 || line[len - 1] != BACKGROUND_CHAR) {
        return 0;
    }
    line[--len] = '\0';
    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';                /* blanks before the '&' */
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

        if (n == 0) {                   /* Ctrl+D */
            write_str(STDOUT_FILENO, "\n" BYE_MSG);
            break;
        }
        if (n < 0) {
            perror("read");
            break;
        }
        int background = extract_background_flag(line);
        strncpy(cmdline, line, CMD_SIZE - 1);   /* tokenize() modifies line */
        cmdline[CMD_SIZE - 1] = '\0';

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
        if (background) {
            run_background(&pipeline, cmdline, &result);
        } else {
            run_foreground(&pipeline, &result);
        }
    }
    return EXIT_SUCCESS;
}
