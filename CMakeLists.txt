# CMakeLists.txt

# Set the minimum required version of CMake
cmake_minimum_required(VERSION 3.10)

# Define the project name
project(GtkShmExample C)

# Find the PkgConfig tool, which helps locate libraries like GTK4
find_package(PkgConfig REQUIRED)

# Use PkgConfig to find GTK4 and set up variables (GTK4_LIBRARIES, GTK4_INCLUDE_DIRS)
pkg_check_modules(GTK4 REQUIRED gtk4)

# --- Define the writer executable ---
add_executable(writer writer.c)

# Link the writer against the real-time (rt) and math (m) libraries
target_link_libraries(writer PRIVATE rt m)


# --- Define the reader executable ---
add_executable(reader reader.c)

# Add GTK4's include directories to the reader's build settings
target_include_directories(reader PRIVATE ${GTK4_INCLUDE_DIRS})

# Link the reader against the GTK4, real-time (rt), and math (m) libraries
target_link_libraries(reader PRIVATE ${GTK4_LIBRARIES} rt m)

