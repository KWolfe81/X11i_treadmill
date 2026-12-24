string(TIMESTAMP now "%Y-%m-%d %H:%M:%S")
file(WRITE ${OUT} "#define BUILD_TIME \"${now}\"\n")
