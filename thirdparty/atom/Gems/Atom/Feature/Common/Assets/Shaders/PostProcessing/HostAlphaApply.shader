{
    "Source" : "HostAlphaApply.azsl",

    "DepthStencilState" : {
        "Depth" : { "Enable" : false }
    },

    "GlobalTargetBlendState" : {
        "Enable" : true,
        "BlendSource" : "Zero",
        "BlendDest" : "One",
        "BlendOp" : "Add",
        "BlendAlphaSource" : "One",
        "BlendAlphaDest" : "Zero",
        "BlendAlphaOp" : "Add"
    },

    "ProgramSettings":
    {
        "EntryPoints":
        [
            {
                "name": "MainVS",
                "type": "Vertex"
            },
            {
                "name": "MainPS",
                "type": "Fragment"
            }
        ]
    }
}
