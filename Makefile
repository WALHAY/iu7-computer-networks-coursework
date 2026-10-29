.PHONY: all test unit integration load sanitize clean run
all test unit integration load sanitize clean run:
	$(MAKE) -C code $@
