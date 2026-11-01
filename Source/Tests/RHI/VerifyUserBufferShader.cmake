execute_process(COMMAND "${DXC}" -dumpbin "${SHADER}"
    RESULT_VARIABLE result OUTPUT_VARIABLE assembly ERROR_VARIABLE errors)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Could not inspect user-buffer DXIL: ${errors}")
endif()

if(NOT assembly MATCHES "@dx.op.createHandleFromHeap" OR
   NOT assembly MATCHES "@dx.op.rawBufferLoad" OR
   NOT assembly MATCHES "@dx.op.rawBufferStore")
    message(FATAL_ERROR "User-buffer shader must use native heap indexing and raw buffer accesses")
endif()
if(assembly MATCHES "[\r\n][ \t]*(br|switch|indirectbr|callbr)[ \t]" OR
   assembly MATCHES "@dx.op.createHandleFromHeap\\([^\r\n]*i1 true\\)")
    message(FATAL_ERROR "User-buffer shader introduced control flow or nonuniform heap indexing")
endif()
