CC      := gcc
CFLAGS  := -std=c11 -Wall -Wextra -Wpedantic -O2 -g
LDLIBS  := -pthread
BUILD   := build

# make NO_SYNC=1  → 락을 제거한 빌드 (7단계 경쟁 상태 재현용)
ifeq ($(NO_SYNC),1)
CFLAGS  += -DNO_SYNC
BUILD   := build-nosync
endif

SERVER  := $(BUILD)/server
LEGACY  := $(BUILD)/legacy_server
TEST    := $(BUILD)/test_shm
COUNTER := $(BUILD)/counter

.PHONY: all test compare clean
all: $(SERVER) $(LEGACY) $(TEST) $(COUNTER)

$(BUILD):
	mkdir -p $@

$(SERVER): src/server.c src/shm_history.c src/config.c src/*.h | $(BUILD)
	$(CC) $(CFLAGS) src/server.c src/shm_history.c src/config.c -o $@ $(LDLIBS)

$(LEGACY): legacy/legacy_server.c src/config.c src/config.h | $(BUILD)
	$(CC) $(CFLAGS) legacy/legacy_server.c src/config.c -o $@ $(LDLIBS)

$(TEST): tests/test_shm.c src/shm_history.c src/shm_history.h | $(BUILD)
	$(CC) $(CFLAGS) tests/test_shm.c src/shm_history.c -o $@ $(LDLIBS)

# 직접 측정용 카운터 실험 (mini/)
$(COUNTER): mini/counter.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

test: $(TEST)
	./$(TEST)

# 개선 전/후 비교 (6단계). 결과는 results/ 에 저장
compare: all
	./tests/compare.sh

clean:
	rm -rf build build-nosync
