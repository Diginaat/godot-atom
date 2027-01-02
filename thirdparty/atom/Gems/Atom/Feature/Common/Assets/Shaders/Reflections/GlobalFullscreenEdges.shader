{
    "Source" : "GlobalFullscreenEdges.azsl",

    "RasterState" :
    {
        "CullMode" : "Back"
    },

    "DepthStencilState" :
    {
        "Depth" :
        {
            "Enable" : false
        },
        "Stencil" :
        {
            "Enable" : true,
            "ReadMask" : "0xBF",
            "WriteMask" : "0x00",
            "FrontFace" :
            {
                "Func" : "Equal",
                "DepthFailOp" : "Keep",
                "FailOp" : "Keep",
                "PassOp" : "Keep"
            }
        }
    },

    // The reflection takes the place of what was there, and the ambient light is added to the light of the forward pass.
    "TargetBlendStates" :
    [
        {
            "Key" : 1,
            "Value" :
            {
                "Enable" : true,
                "BlendSource" : "One",
                "BlendDest" : "One",
                "BlendOp" : "Add",
                "BlendAlphaSource" : "Zero",
                "BlendAlphaDest" : "One",
                "BlendAlphaOp" : "Add"
            }
        }
    ],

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
    },

    "Supervariants":
    [
        {
            "Name": "NoMSAA",
            "AddBuildArguments": {
                "azslc": ["--no-ms"]
            }
        }
    ]  
}
