.PHONY: all test unit integration sanitize clean run
all test unit integration sanitize clean run:
	$(MAKE) -C code $@
