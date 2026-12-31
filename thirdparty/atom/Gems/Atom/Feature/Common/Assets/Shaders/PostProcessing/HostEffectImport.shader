{
    "Source" : "HostEffectImport.azsl",

    "DepthStencilState" : {
        "Depth" : { "Enable" : false }
    },

    "GlobalTargetBlendState":
    {
        "Enable": true,
        "BlendSource": "One",
        "BlendDest": "Zero",
        "BlendOp": "Add",
        "BlendAlphaSource": "Zero",
        "BlendAlphaDest": "One",
        "BlendAlphaOp": "Add"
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
