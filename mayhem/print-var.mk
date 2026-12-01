# make -f Makefile -f print-var.mk print-VAR  -> prints automake's expansion of VAR
print-%:
	@echo '$($*)'
