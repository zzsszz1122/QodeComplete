cmake_minimum_required(VERSION 3.21)

project(QodeComplete LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(QtCreator REQUIRED COMPONENTS Core)
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network)

add_qtc_plugin(QodeComplete
  PLUGIN_DEPENDS
    QtCreator::Core
    QtCreator::TextEditor
  DEPENDS
    QtCreator::ExtensionSystem
    QtCreator::Utils
    Qt::Core
    Qt::Gui
    Qt::Widgets
    Qt::Network
  SOURCES
    QodeComplete.json.in
    QodeComplete.qrc
    src/qodecompleteplugin.h
    src/qodecompleteplugin.cpp
    src/qodecompletesettings.h
    src/qodecompletesettings.cpp
    src/providerprofiles.h
    src/providerprofiles.cpp
    src/providerprofilesui.h
    src/providerprofilesui.cpp
    src/completionengine.h
    src/completionengine.cpp
    src/completioncontroller.h
    src/completioncontroller.cpp
    src/llmsuggestion.h
    src/llmsuggestion.cpp
    src/textprocessor.h
    src/textprocessor.cpp
    src/contextprovider.h
    src/contextprovider.cpp
    src/projectindex.h
    src/projectindex.cpp
    src/editops.h
    src/editops.cpp
    src/buttonaspect.h
)

target_include_directories(QodeComplete PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if (MSVC)
  target_compile_options(QodeComplete PRIVATE /utf-8)
endif()

# convenient "run Qt Creator with this plugin" target when building against a
# Qt Creator build tree
get_target_property(QtCreatorCorePath QtCreator::Core LOCATION)
find_program(QtCreatorExecutable
  NAMES qtcreator "Qt Creator"
  PATHS
    "${QtCreatorCorePath}/../../../bin"
    "${QtCreatorCorePath}/../../../MacOS"
  NO_DEFAULT_PATH
)
if (QtCreatorExecutable)
  add_custom_target(RunQtCreatorWithQodeComplete
    COMMAND ${QtCreatorExecutable} -pluginpath $<TARGET_FILE_DIR:QodeComplete>
    DEPENDS QodeComplete
  )
endif()
