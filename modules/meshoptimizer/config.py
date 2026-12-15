def can_build(env, platform):
    # Having this on release by default, it's small and a lot of users like to do procedural stuff
    return not env["disable_3d"]


def configure(env):
    pass


def get_doc_classes():
    return ["MeshClusterBuilder"]


def get_doc_path():
    return "doc_classes"
