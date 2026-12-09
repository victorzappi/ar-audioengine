# CMakeLists.txt in the libraries directory

add_library(libraries INTERFACE)

# Fir has no external dependency, so unlike the libraries below it's always
# built and available to any project (no ADD_* detection needed)
add_library(Fir STATIC Fir/Fir.cpp)
target_include_directories(Fir PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Fir)
target_link_libraries(libraries INTERFACE Fir)

if(ADD_LIBSNDFILE)
    add_library(AudioFile STATIC AudioFile/AudioFileUtilities.cpp)
    target_link_libraries(AudioFile PRIVATE dependencies)
    target_include_directories(AudioFile PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/AudioFile)
    target_link_libraries(libraries INTERFACE AudioFile)
endif()

if(ADD_ONNXRUNTIME)
    add_library(OrtModel STATIC OrtModel/OrtModel.cpp)
    target_link_libraries(OrtModel PRIVATE dependencies)
    target_include_directories(OrtModel PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/OrtModel)
    target_link_libraries(libraries INTERFACE OrtModel)
endif()

if(ADD_QNN)
    # clean-room wrapper: uses only the public QNN API (headers + dl), no SDK sample source
    add_library(QnnModel STATIC QnnModel/QnnModel.cpp)
    target_include_directories(QnnModel PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/QnnModel)
    target_link_libraries(QnnModel PUBLIC dependencies)
    target_link_libraries(libraries INTERFACE QnnModel)
    
    # add profiler as well
    add_library(QnnProfiler STATIC QnnProfiler/QnnProfiler.cpp)
    target_include_directories(QnnProfiler PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/QnnProfiler)
    target_link_libraries(QnnProfiler PUBLIC QnnModel)
    target_link_libraries(libraries INTERFACE QnnProfiler)
endif()
