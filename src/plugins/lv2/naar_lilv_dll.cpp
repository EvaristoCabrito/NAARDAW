// naar-lilv.dll (etapa 9, D-108): o lilv, sratom, sord, serd e zix estáticos
// do vcpkg numa DLL só, com as funções de naar_lilv.def. O naar.exe, o
// naar-scan.exe e o naar-plughost.exe a carregam com /DELAYLOAD, só quando um
// plugin LV2 é varrido ou aberto. Este arquivo não tem código: a DLL é só o
// que o .def puxa das bibliotecas.
