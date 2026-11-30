/* 보고서의 (Node*)shm_addr = head; 가 C에서 무슨 의미인지 확인 */
#include <stddef.h>
typedef struct Node { int no; struct Node *next; } Node;
int main(void) {
    char *shm_addr = NULL;
    Node *head = NULL;
    (Node*)shm_addr = head;   /* 캐스트 결과는 lvalue가 아님 -> 컴파일 에러 */
    return 0;
}
