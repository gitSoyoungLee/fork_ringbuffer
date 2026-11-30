#ifndef CONFIG_H
#define CONFIG_H

typedef struct {
    int port;           /* Port          (기본 8080) */
    int max_childs;     /* MaxChilds     */
    int max_idle;       /* MaxIdleNum    */
    int min_idle;       /* MinIdleNum    */
    int start_process;  /* StartProcess  */
    int max_history;    /* MaxHistory    */
    int interval;       /* HistoryInterval: 출력 주기(초, 기본 10) */
} ServerConfig;

/* "Key Value" 또는 "Key: Value" 형식, # 주석 허용. 실패 시 -1 */
int config_load(const char *path, ServerConfig *cfg);

#endif
