CC      := gcc
CFLAGS  := -std=c11 -Wall -Wextra -Wpedantic -O0 -g
LDLIBS  := -pthread

BINS := exp1_pointer_in_shm exp2_mutex_scope

.PHONY: all clean cast-error
all: $(BINS)

exp1_pointer_in_shm: exp1_pointer_in_shm.c
	$(CC) $(CFLAGS) $< -o $@

exp2_mutex_scope: exp2_mutex_scope.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

# 의도적으로 실패하는 타깃: cast-as-lvalue 가 컴파일 에러임을 보여 준다
cast-error:
	-$(CC) $(CFLAGS) -c exp0_cast_lvalue.c -o /dev/null

clean:
	rm -f $(BINS)
