from conan import ConanFile
from conan.errors import ConanException
from conan.tools.files import copy
from conan.tools.scm import Git
import os


class JoltConan(ConanFile):
    python_requires = "ysm_dependency_base/0.1@ysm/stable"
    python_requires_extend = "ysm_dependency_base.YsmDependencyBaseConan"

    name = "jolt"
    version = "5.7.0"
    license = "MIT"
    package_type = "static-library"
    settings = "os", "arch", "compiler", "build_type"
    exports_sources = "patches/*"
    options = {"fPIC": [True, False]}
    default_options = {"fPIC": True}

    def source(self):
        super().source()
        actual = Git(self).get_commit()
        expected = self._source_data["commit"]
        if actual != expected:
            raise ConanException(f"Jolt {self.version} checkout is {actual}; expected {expected}")

    def package(self):
        super().package()
        copy(self, "LICENSE", self.source_folder, os.path.join(self.package_folder, "licenses"))

    def package_info(self):
        super().package_info()
        # Debug must agree on asserts and inline types across the library boundary.
        if self.settings.build_type == "Debug":
            self.cpp_info.libs = ["Joltd"]
            self.cpp_info.defines = ["JPH_DEBUG"]
        if self._target_os == "linux":
            self.cpp_info.system_libs = ["pthread"]
