from conan import ConanFile


class CryptoPPModernConan(ConanFile):
    python_requires = "ysm_dependency_base/0.1@ysm/stable"
    python_requires_extend = "ysm_dependency_base.YsmDependencyBaseConan"

    name = "cryptopp-modern"
    version = "2026.12.0"
    license = "BSL-1.0 AND BSD-3-Clause"
    package_type = "static-library"
    settings = "os", "arch", "compiler", "build_type"
    exports_sources = "patches/*", "src/*"
    options = {"fPIC": [True, False]}
    default_options = {"fPIC": True}

    def requirements(self):
        super().requirements()
        if self._target_os == "android":
            self.requires("cpu_features/0.11.0@ysm/stable")
