# Pure application admission/catalog. Concrete Session and wire codecs are consumers.
qt_add_library(novaterm_capabilities STATIC
    CapabilityTypes.h CapabilityRegistry.h CapabilityRegistry.cpp
    CapabilityResult.h CapabilityAuthorization.h CapabilityAuthorization.cpp
    CapabilityDispatcher.h CapabilityDispatcher.cpp)
target_include_directories(novaterm_capabilities PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(novaterm_capabilities PUBLIC Qt6::Core)
