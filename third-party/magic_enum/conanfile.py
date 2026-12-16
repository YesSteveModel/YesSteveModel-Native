from conan import ConanFile


class MagicEnumConan(ConanFile):
    python_requires = "ysm_dependency_base/0.1@ysm/stable"
    python_requires_extend = "ysm_dependency_base.YsmDependencyBaseConan"

    settings = "os", "arch", "compiler", "build_type"
    exports_sources = "patches/*", "src/*"
    name = "magic_enum"
    version = "0.10.0"
    license = ""
    package_type = "header-library"
