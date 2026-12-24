# native-test-snap_badrec：即时存档读入端的坏输入（长度 / 个数 / 偏移从文件读出后的加、乘、分配、拷贝；runtime/src/snapfmt.h、snap_memfile.h），按 ASan 编；苹果与 Linux 都跑
NATIVE_TEST_OWN += snap_badrec
.PHONY: native-test-snap_badrec
native-test-snap_badrec:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-unused-function -g -fsanitize=address -fno-omit-frame-pointer -o $(BUILD)/tests/t_snap_badrec runtime/tests/t_snap_badrec.c
	$(BUILD)/tests/t_snap_badrec
TEST_TARGETS += native-test-snap_badrec
