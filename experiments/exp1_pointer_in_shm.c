/*
 * 추정 1 검증: 자식이 malloc한 노드의 "주소"를 공유 메모리에 넣으면
 * 부모에서 그 주소는 무엇을 가리키는가?
 */
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/wait.h>

typedef struct Node { int no; char ip[16]; struct Node *next; } Node;

int main(void) {
    int shmid = shmget(IPC_PRIVATE, sizeof(Node *), IPC_CREAT | 0600);
    Node **shared_head = shmat(shmid, NULL, 0);   /* fork 전에 attach */
    *shared_head = NULL;

    /* fork 전에 부모 힙에 노드 하나를 만들어 둔다 (자식도 COW 사본을 갖게 됨) */
    Node *before = malloc(sizeof(Node));
    before->no = 0; strcpy(before->ip, "PARENT-OLD");

    pid_t pid = fork();
    if (pid == 0) {
        /* 자식: 기존 노드를 "수정"하고, 새 노드도 만든다 */
        strcpy(before->ip, "CHILD-EDIT");
        Node *n = malloc(sizeof(Node));
        n->no = 1; strcpy(n->ip, "10.0.0.1"); n->next = before;
        *shared_head = n;      /* 주소값(숫자)만 공유 메모리에 복사됨 */
        printf("[child  %d] head=%p  head->ip=%s  head->next->ip=%s\n",
               getpid(), (void *)n, n->ip, n->next->ip);
        fflush(stdout);        /* _exit()는 stdio 버퍼를 비우지 않음 */
        _exit(0);
    }
    waitpid(pid, NULL, 0);

    Node *h = *shared_head;
    printf("[parent %d] shm에서 읽은 head=%p (같은 숫자)\n", getpid(), (void *)h);
    printf("[parent %d] before->ip = %s   (자식이 고친 값이 안 보임: COW 사본)\n",
           getpid(), before->ip);
    printf("[parent %d] h->ip 를 읽어 보면...\n", getpid());
    fflush(stdout);
    printf("[parent %d] h->ip = \"%.15s\" (자식의 \"10.0.0.1\"이 아님)\n", getpid(), h->ip);

    shmdt(shared_head);
    shmctl(shmid, IPC_RMID, NULL);
    return 0;
}
