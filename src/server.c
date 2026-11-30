/*
 * Pre-forked 서버 + 공유 메모리 원형 큐 (접속 기록)
 *
 *   부모: 설정 로드 → 공유 메모리 생성(fork 전) → 자식 StartProcess 개 fork
 *         → SIGALRM 마다 원형 큐를 최신순 출력, SIGINT 시 자식 SIGTERM 후 정리
 *   자식: accept → 기록 스레드 생성(공유 메모리 insert) → join → 응답 → close
 *
 * 응답 본문에 발급된 No. 를 담아서, 테스트가 클라이언트 쪽에서 모든 번호를 수집해
 * 중복/누락을 검사할 수 있게 했다.
 */
#define _GNU_SOURCE
#include "config.h"
#include "shm_history.h"

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static SharedHistory *g_hist;
static ServerConfig   g_cfg;
static pid_t         *g_children;           /* 크기 start_process */
static pid_t          g_parent_pid;

static volatile sig_atomic_t g_print_flag;  /* SIGALRM / SIGUSR1 */
static volatile sig_atomic_t g_stop_flag;   /* SIGINT / SIGTERM  */
static volatile sig_atomic_t g_child_flag;  /* SIGCHLD           */

/* ===================== 시그널 핸들러: 플래그만 세운다 ===================== */
static void on_alarm(int sig) { (void)sig; g_print_flag = 1; }
static void on_stop(int sig)  { (void)sig; g_stop_flag = 1; }
static void on_child(int sig) { (void)sig; g_child_flag = 1; }

static void set_handler(int sig, void (*fn)(int))
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = fn;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
}

/* ===================== 자식 프로세스 ===================== */
typedef struct {
    struct sockaddr_in peer;
    unsigned long      no;      /* 스레드가 채워 주는 발급 번호 */
} RecordJob;

/* 과제 요구: 공유 메모리 접근은 별도 스레드에서 */
static void *record_thread(void *arg)
{
    RecordJob *job = arg;
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &job->peer.sin_addr, ip, sizeof ip);
    job->no = history_insert(g_hist, ip, ntohs(job->peer.sin_port),
                             getpid(), time(NULL));
    return NULL;
}

static void handle_client(int cfd, const struct sockaddr_in *peer)
{
    char req[2048];
    (void)recv(cfd, req, sizeof req, 0);    /* 요청 내용은 이 예제에서 사용하지 않음 */

    RecordJob job = { .peer = *peer, .no = 0 };
    pthread_t tid;
    if (pthread_create(&tid, NULL, record_thread, &job) == 0)
        pthread_join(tid, NULL);

    char body[128], resp[256];
    int blen = snprintf(body, sizeof body, "No=%lu PID=%d\n", job.no, (int)getpid());
    int rlen = snprintf(resp, sizeof resp,
                        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                        "Content-Length: %d\r\nConnection: close\r\n\r\n%s",
                        blen, body);
    (void)send(cfd, resp, (size_t)rlen, MSG_NOSIGNAL);
}

static void child_main(int lfd)
{
    /* 부모에게서 물려받은 시그널 설정 되돌리기 */
    signal(SIGINT, SIG_IGN);          /* Ctrl+C 는 부모가 처리 → SIGTERM 으로 전달 */
    signal(SIGTERM, SIG_DFL);
    signal(SIGALRM, SIG_DFL);
    signal(SIGUSR1, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);

    /* 부모가 SIGKILL 등으로 갑자기 죽으면 커널이 자식에게 SIGTERM 을 보내게 한다.
     * (고아 자식이 남아 포트와 공유 메모리를 계속 붙잡는 것을 방지)
     * prctl 호출 전에 이미 부모가 죽었을 수 있으므로 getppid 로 한 번 더 확인 */
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (getppid() != g_parent_pid)
        _exit(0);

    for (;;) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        int cfd = accept(lfd, (struct sockaddr *)&peer, &plen);
        if (cfd < 0) {
            if (errno == EINTR)
                continue;
            perror("accept");
            continue;
        }
        handle_client(cfd, &peer);
        close(cfd);
    }
}

/* ===================== 부모 프로세스 ===================== */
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
    HistoryRecord *snap = malloc(sizeof *snap * (size_t)g_cfg.max_history);
    unsigned long total;
    int n = history_snapshot(g_hist, snap, &total);    /* 락은 여기서만 */

    /* 이하 출력은 락 밖에서 */
    printf("========= Connection History (latest %d of %lu requests) =========\n",
           n, total);
    printf("No.\tIP\t\tPort\tPID\tTime\n");
    for (int i = 0; i < n; i++) {
        char tbuf[32];
        struct tm tm;
        localtime_r(&snap[i].time, &tm);
        strftime(tbuf, sizeof tbuf, "%a %b %d %H:%M:%S %Y", &tm);
        printf("%lu\t%s\t%u\t%d\t%s\n", snap[i].no, snap[i].ip,
               snap[i].port, (int)snap[i].pid, tbuf);
    }
    printf("==================================================================\n");
    fflush(stdout);
    free(snap);
}

static void reap_children(int lfd)
{
    pid_t pid;
    while ((pid = waitpid(-1, NULL, WNOHANG)) > 0) {    /* 좀비 방지 */
        for (int i = 0; i < g_cfg.start_process; i++) {
            if (g_children[i] == pid) {
                printf("[%d] child process terminated.\n", (int)pid);
                g_children[i] = g_stop_flag ? 0 : spawn_child(lfd);   /* 비정상 종료 시 보충 */
            }
        }
    }
}

static int open_listener(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in addr = { .sin_family = AF_INET,
                                .sin_port = htons((unsigned short)port),
                                .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(fd, 512) < 0) {
        perror("bind/listen");
        close(fd);
        return -1;
    }
    return fd;
}

int main(int argc, char **argv)
{
    const char *conf = argc > 1 ? argv[1] : "httpd.conf";
    if (config_load(conf, &g_cfg) < 0)
        return 1;
    setvbuf(stdout, NULL, _IOLBF, 0);

    int lfd = open_listener(g_cfg.port);
    if (lfd < 0)
        return 1;

    g_parent_pid = getpid();

    /* ① 공유 메모리는 fork 전에 생성·초기화 */
    int shmid;
    g_hist = history_create(g_cfg.max_history, &shmid);
    if (!g_hist)
        return 1;
    printf("shm id=%d size=%zu bytes (MaxHistory=%d)\n", shmid,
           history_size(g_cfg.max_history), g_cfg.max_history);

    /* ② 시그널 설정. 메인 루프 밖에서는 막아 두고 sigsuspend 에서만 받는다
     *    (플래그 검사와 대기 사이의 경쟁 상태 방지) */
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGALRM);
    sigaddset(&block, SIGUSR1);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &old);
    set_handler(SIGALRM, on_alarm);
    set_handler(SIGUSR1, on_alarm);     /* 테스트용: 즉시 출력 */
    set_handler(SIGINT, on_stop);
    set_handler(SIGTERM, on_stop);
    set_handler(SIGCHLD, on_child);

    /* ③ pre-fork */
    g_children = calloc((size_t)g_cfg.start_process, sizeof *g_children);
    for (int i = 0; i < g_cfg.start_process; i++)
        g_children[i] = spawn_child(lfd);
    printf("server ready on port %d (pid %d)\n", g_cfg.port, (int)getpid());

    alarm((unsigned)g_cfg.interval);
    while (!g_stop_flag) {
        sigsuspend(&old);                 /* 시그널이 올 때까지 잠든다 */
        if (g_child_flag) {
            g_child_flag = 0;
            reap_children(lfd);
        }
        if (g_print_flag) {
            g_print_flag = 0;
            print_history();
            alarm((unsigned)g_cfg.interval);
        }
    }

    /* ④ 종료: 자식에게 SIGTERM → 모두 회수 → 마지막 기록 출력 → 공유 메모리 해제 */
    for (int i = 0; i < g_cfg.start_process; i++)
        if (g_children[i] > 0)
            kill(g_children[i], SIGTERM);
    pid_t pid;
    while ((pid = wait(NULL)) > 0)
        printf("[%d] child process terminated.\n", (int)pid);
    print_history();
    history_destroy(g_hist);              /* 마지막 detach → 커널이 세그먼트 해제 */
    close(lfd);
    free(g_children);
    printf("server terminated.\n");
    return 0;
}
