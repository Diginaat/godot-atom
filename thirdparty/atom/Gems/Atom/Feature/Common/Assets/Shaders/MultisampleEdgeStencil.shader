{
    "Source" : "MultisampleEdgeStencil.azsl",

    "RasterState" :
    {
        "CullMode" : "Back"
    },

    "DepthStencilState" :
    {
        "Depth" :
        {
            "Enable" : false,
            "WriteMask" : "Zero"
        },
        "Stencil" :
        {
            "Enable" : true,
            "ReadMask" : "0x83", // UseDiffuseGIPass and UseIBLSpecularPass: nothing else needs the edges, such as the sky
            "WriteMask" : "0x20", // see MultisampleEdge in RenderCommon.h
            "FrontFace" :
            {
                "Func" : "NotEqual",
                "DepthFailOp" : "Keep",
                "FailOp" : "Keep",
                "PassOp" : "Replace"
            }
        }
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
