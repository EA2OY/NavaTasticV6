#!/usr/bin/env python3
# trunk-ignore-all(ruff/F821)
# trunk-ignore-all(flake8/F821)
#
# Los assert() de las librerias guardan __FILE__, y con el la ruta completa de la carpeta donde se
# compila. Se recorta para que el binario no lleve rutas del ordenador que lo genero.
Import("env")

env.Append(
    CCFLAGS=[
        "-ffile-prefix-map=%s=pio" % env.subst("$PROJECT_CORE_DIR"),
        "-ffile-prefix-map=%s=fw" % env.subst("$PROJECT_DIR"),
    ]
)
