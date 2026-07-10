#!/usr/bin/env python
# -*- coding: utf-8 -*-

import os
import sys

sdk_env_name = "MY_SDK_PATH"
custom_component_path_name = "CUSTOM_COMPONENTS_PATH"

# Use the framework bundled next to this project by default.
sdk_path = "/home/zbx16/hi_aiot_solution/open_source/c_cpp_project_framework"
try:
    if os.environ[sdk_env_name] and os.path.exists(os.environ[sdk_env_name]):
        sdk_path = os.environ[sdk_env_name]
except Exception:
    pass
print("-- SDK_PATH:{}".format(sdk_path))

# Get custom components path.
custom_components_path = None
try:
    if (os.environ[custom_component_path_name]
            and os.path.exists(os.environ[custom_component_path_name])):
        custom_components_path = os.environ[custom_component_path_name]
except Exception:
    pass
print("-- CUSTOM_COMPONENTS_PATH:{}".format(custom_components_path))

# Execute project script from SDK.
project_file_path = sdk_path + "/tools/cmake/project.py"
with open(project_file_path) as project_file:
    exec(project_file.read())
