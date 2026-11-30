/*
 * [비교용] 2023년 과제 보고서에 적힌 방식을 그대로 재구성한 서버.
 * 원본 소스가 아니라, 보고서의 서술을 바탕으로 같은 구조를 다시 만든 것이다.
 *
 *   - 각 자식이 malloc 링크드 리스트로 자기 접속 기록을 관리 (No. 는 자식 로컬 카운터)
 *   - MaxHistory 를 넘으면 자기 리스트에서 가장 오래된 노드를 free
 *   - 동기화: 일반 전역 변수 pthread_mutex (fork 후 프로세스마다 사본)
 *   - 공유: 리스트의 "출력 결과 문자열"을 sprintf 로 shm_addr(char*) 에 씀
 *   - 공유 메모리: 고정 key 로 shmget, 정상 종료(SIGINT) 시에만 IPC_RMID
 *
 * 개선판(src/server.c)과 네트워크/시그널/응답 형식은 동일하게 맞췄다.
 */
#define _GNU_SOURCE
#include "../src/config.h"

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LINE_MAX_LEN 96

typedef struct Node {
    unsigned long no;
    char ip[INET_ADDRSTRLEN];
    unsigned short port;
    pid_t pid;
    time_t time;
    struct Node *next;
} Node;

static pthread_mutex_t linkedlist_mutex = PTHREAD_MUTEX_INITIALIZER; /* 일반 전역 */
static char *shm_addr;
static size_t shm_size;
static ServerConfig g_cfg;
static pid_t *g_children;

/* 자식 로컬 상태 */
static Node *head;
static int list_len;
static unsigned long local_no;

static volatile sig_atomic_t g_print_flag, g_stop_flag, g_child_flag;
static void on_alarm(int s) { (void)s; g_print_flag = 1; }
static void on_stop(int s)  { (void)s; g_stop_flag = 1; }
static void on_child(int s) { (void)s; g_child_flag = 1; }
static void set_handler(int sig, void (*fn)(int))
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = fn;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
}

typedef struct { struct sockaddr_in peer; unsigned long no; } RecordJob;

static void *record_thread(void *arg)
{
    RecordJob *job = arg;
    pthread_mutex_lock(&linkedlist_mutex);          /* 다른 프로세스는 막지 못함 */

    Node *n = malloc(sizeof *n);
    n->no = ++local_no;                              /* 자식마다 1부터 */
    inet_ntop(AF_INET, &job->peer.sin_addr, n->ip, sizeof n->ip);
    n->port = ntohs(job->peer.sin_port);
    n->pid = getpid();
    n->time = time(NULL);
    n->next = head;                                  /* 최신이 맨 앞 */
    head = n;
    if (++list_len > g_cfg.max_history) {            /* 가장 오래된(맨 끝) 노드 삭제 */
        Node *p = head;
        while (p->next->next)
            p = p->next;
        free(p->next);
        p->next = NULL;
        list_len--;
    }

    /* 리스트 출력 결과 문자열을 공유 메모리에 통째로 씀 (다른 자식과 같은 버퍼) */
    char *w = shm_addr;
    for (Node *p = head; p; p = p->next)
        w += sprintf(w, "%lu\t%s\t%u\t%d\t%ld\n", p->no, p->ip, p->port,
                     (int)p->pid, (long)p->time);

    job->no = n->no;
    pthread_mutex_unlock(&linkedlist_mutex);
    return NULL;
}

static void handle_client(int cfd, const struct sockaddr_in *peer)
{
    char req[2048];
    (void)recv(cfd, req, sizeof req, 0);
    RecordJob job = { .peer = *peer, .no = 0 };
    pthread_t tid;
    if (pthread_create(&tid, NULL, record_thread, &job) == 0)
        pthread_join(tid, NULL);
    char body[128], resp[256];
    int blen = snprintf(body, sizeof body, "No=%lu PID=%d\n", job.no, (int)getpid());
    int rlen = snprintf(resp, sizeof resp,
                        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                        "Content-Length: %d\r\nConnection: close\r\n\r\n%s", blen, body);
    (void)send(cfd, resp, (size_t)rlen, MSG_NOSIGNAL);
}

static void child_main(int lfd)
{
    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_DFL);
    signal(SIGALRM, SIG_DFL);
    signal(SIGUSR1, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    for (;;) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        int cfd = accept(lfd, (struct sockaddr *)&peer, &plen);
        if (cfd < 0) {
            if (errno != EINTR)
                perror("accept");
            continue;
        }
        handle_client(cfd, &peer);
        close(cfd);
    }
}

static pid_t spawn_child(int lfd)
{
    pid_t pid = fork();
    if (pid == 0) {
        child_main(lfd);
        _exit(0);
    }
    if (pid > 0)
        printf("[%d] child process forked.\n", (int)pid);
    return pid;
}

static void print_history(void)
{
    printf("========= Connection History =========\n");
    printf("No.\tIP\t\tPort\tPID\tTime\n");
    fwrite(shm_addr, 1, strnlen(shm_addr, shm_size), stdout);
    printf("======================================\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    const char *conf = argc > 1 ? argv[1] : "httpd.conf";
    if (config_load(conf, &g_cfg) < 0)
        return 1;
    setvbuf(stdout, NULL, _IOLBF, 0);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in addr = { .sin_family = AF_INET,
                                .sin_port = htons((unsigned short)g_cfg.port),
                                .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(lfd, 512) < 0) {
        perror("bind/listen");
        return 1;
    }

    /* 고정 key 로 생성, 삭제 예약 없음 */
    shm_size = (size_t)g_cfg.max_history * LINE_MAX_LEN;
    int shmid = shmget((key_t)(40000 + g_cfg.port), shm_size, IPC_CREAT | 0666);
    if (shmid == -1) {
        perror("shmget");
        return 1;
    }
    shm_addr = shmat(shmid, NULL, 0);
    memset(shm_addr, 0, shm_size);
    printf("shm id=%d size=%zu bytes (MaxHistory=%d)\n", shmid, shm_size, g_cfg.max_history);

    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGALRM); sigaddset(&block, SIGUSR1); sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM); sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &old);
    set_handler(SIGALRM, on_alarm);
    set_handler(SIGUSR1, on_alarm);
    set_handler(SIGINT, on_stop);
    set_handler(SIGTERM, on_stop);
    set_handler(SIGCHLD, on_child);

    g_children = calloc((size_t)g_cfg.start_process, sizeof *g_children);
    for (int i = 0; i < g_cfg.start_process; i++)
        g_children[i] = spawn_child(lfd);
    printf("server ready on port %d (pid %d)\n", g_cfg.port, (int)getpid());

    alarm((unsigned)g_cfg.interval);
    while (!g_stop_flag) {
        sigsuspend(&old);
        if (g_child_flag) {
            g_child_flag = 0;
            while (waitpid(-1, NULL, WNOHANG) > 0) {}
        }
        if (g_print_flag) {
            g_print_flag = 0;
            print_history();
            alarm((unsigned)g_cfg.interval);
        }
    }
    for (int i = 0; i < g_cfg.start_process; i++)
        kill(g_children[i], SIGTERM);
    while (wait(NULL) > 0) {}
    print_history();
    shmdt(shm_addr);
    shmctl(shmid, IPC_RMID, NULL);       /* 정상 종료 경로에서만 삭제 */
    close(lfd);
    free(g_children);
    printf("server terminated.\n");
    return 0;
}
