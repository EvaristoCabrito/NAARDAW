# Opções comuns a todos os alvos próprios do NAAR (seção 13 da espec).

function(naar_target_defaults target)
  target_compile_options(${target} PRIVATE
    /W4 /WX /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor /EHsc
    # C4324: preenchimento por alignas é intencional (filas sem falso compartilhamento).
    /wd4324
    $<$<NOT:$<CONFIG:Debug>>:/Gy /Gw>)
  target_compile_definitions(${target} PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    # Verificador da thread de áudio: ligado só em Debug.
    NAAR_RT_CHECK=$<IF:$<CONFIG:Debug>,1,0>
    NAAR_PROFILE=$<IF:$<BOOL:${NAAR_PROFILE}>,1,0>)
  target_link_options(${target} PRIVATE $<$<NOT:$<CONFIG:Debug>>:/OPT:REF /OPT:ICF>)
endfunction()

# Código que pode rodar na thread de áudio: sem RTTI (seção 13).
function(naar_no_rtti target)
  target_compile_options(${target} PRIVATE /GR-)
endfunction()
