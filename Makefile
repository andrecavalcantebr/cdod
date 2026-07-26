# Simple Makefile

PRJ:=$(shell basename "$(CURDIR)")

SRCDIR:=./src
INCDIR:=./inc
LIBDIR:=./lib
OBJDIR:=./obj

RUNTIME_SRCDIR:=$(SRCDIR)/runtime
RUNTIME_OBJDIR:=$(OBJDIR)/runtime
LIBCDOD:=libcdod.a
DISTDIR:=dist

CC := gcc
# CDOD_PREFIX: diretorio absoluto do projeto, embutido no binario cdod em
# build-time - driver.c usa isso pra achar inc/cdod.h e libcdod.a na hora
# de chamar o backend (-c/build completo), ja que a ferramenta ainda nao
# e instalada em lugar nenhum, so roda do proprio diretorio do repo.
CFLAGS := -std=c2x -I $(INCDIR) -I $(SRCDIR) -Wall -Wextra -g -O0 -DDEBUG -MMD -MP -DCDOD_PREFIX=\"$(abspath .)\"
LDLIBS := -lm -fopenmp
LDFLAGS := -L $(OBJDIR) -L $(LIBDIR)


sources:= $(wildcard $(SRCDIR)/*.c)
objects:= $(patsubst $(SRCDIR)/%.c, $(OBJDIR)/%.o, $(sources))

# Runtime C dos programas GERADOS por cdod (ver inc/cdod.h) - unidade de
# build separada, nunca linkada no binario do compilador (colidiria com
# Arena/arena_alloc de src/core.c).
runtime_sources:= $(wildcard $(RUNTIME_SRCDIR)/*.c)
runtime_objects:= $(patsubst $(RUNTIME_SRCDIR)/%.c, $(RUNTIME_OBJDIR)/%.o, $(runtime_sources))

all: $(PRJ) $(LIBCDOD)

vars:
	@echo "PRJ=$(PRJ)"
	@echo "SRCDIR=$(SRCDIR)"
	@echo "INCDIR=$(INCDIR)"
	@echo "LIBDIR=$(LIBDIR)"
	@echo "OBJDIR=$(OBJDIR)"
	@echo "sources=$(sources)"
	@echo "objects=$(objects)"

$(OBJDIR):
	mkdir -p $(OBJDIR)

$(RUNTIME_OBJDIR):
	mkdir -p $(RUNTIME_OBJDIR)

$(OBJDIR)/%.o: $(SRCDIR)/%.c | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(RUNTIME_OBJDIR)/%.o: $(RUNTIME_SRCDIR)/%.c | $(RUNTIME_OBJDIR)
	$(CC) -std=c2x -I $(INCDIR) -Wall -Wextra -g -O0 -MMD -MP -c $< -o $@

$(PRJ): $(objects)
	gcc $(LDFLAGS) $(objects) $(LDLIBS) -o $(PRJ)

$(LIBCDOD): $(runtime_objects)
	ar rcs $(LIBCDOD) $(runtime_objects)

run:
	./$(PRJ)

# Pacote relocavel pronto pra copiar pra outra maquina: dist/bin/cdod se
# localiza sozinho em runtime (ver resolve_cdod_prefix em src/driver.c),
# olhando dois niveis acima de si mesmo por dist/include/cdod.h - nao
# depende de CDOD_PREFIX (que so vale pro binario compilado localmente,
# ./cdod na raiz do repo).
dist: all
	mkdir -p $(DISTDIR)/include $(DISTDIR)/lib $(DISTDIR)/bin $(DISTDIR)/src
	cp $(INCDIR)/cdod.h $(DISTDIR)/include/
	cp $(LIBCDOD) $(DISTDIR)/lib/
	cp $(PRJ) $(DISTDIR)/bin/
	cp tests/cases/00_hello.cdod $(DISTDIR)/src/main.cdod

.PHONY: all clean dist

clean:
	@rm -rf $(OBJDIR) $(PRJ) $(LIBCDOD) build $(DISTDIR)

