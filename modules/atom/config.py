def can_build(env, platform):
    # Everywhere, as a project with these materials can also be opened with another renderer.
    return not env["disable_3d"] and not env["disable_physics_3d"]


def configure(env):
    pass


def get_doc_classes():
    return ["AtomMaterial", "AtomPlant", "AtomSceneStreamer", "AtomTerrain", "AtomTerrainData", "AtomTerrainRegion", "AtomVegetation"]


def get_doc_path():
    return "doc_classes"


def get_icons_path():
    return "icons"
