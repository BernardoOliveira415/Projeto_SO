cmake_minimum_required(VERSION 4.4)
project(projetoSO)

set(CMAKE_CXX_STANDARD 14)

include_directories(files)

add_executable(projetoSO
        files/common.h
        files/gestor_energia.c
        files/Makefile
        files/simulador_postos_carregamento.c
)
