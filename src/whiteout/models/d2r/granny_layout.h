// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// The object layout D2R's files use at type tag 0x80000039. D2R.exe reads the
/// objects in place when the tag matches (sub_140E1DA50), so the layout is fixed
/// and the reader uses these offsets. kExpected is the whole root type tree, as
/// tools/d2r_oracle/layout_dump.py --compact prints it; the install sweep checks
/// every file's tree against it (sameLayout in granny_views.h).

#include <whiteout/common_types.h>

namespace whiteout::models::d2r::detail::layout {

namespace file { // granny_file_info
inline constexpr u64 ArtToolInfo = 0, FromFileName = 16, Textures = 24, Materials = 36, Skeletons = 48,
                     VertexDatas = 60, TriTopologies = 72, Meshes = 84, Models = 96, TrackGroups = 108,
                     Animations = 120, ExtendedData = 132;
}
namespace art_tool {
inline constexpr u64 UnitsPerMeter = 20, UpVector = 48;
}
namespace texture {
inline constexpr u64 FromFileName = 0;
}
namespace material {
inline constexpr u64 Name = 0, Maps = 8, Texture = 20, ExtendedData = 28;
inline constexpr u64 MapStride = 16, MapUsage = 0, MapMaterial = 8;
} // namespace material
namespace skeleton {
inline constexpr u64 Name = 0, Bones = 8;
}
namespace bone {
inline constexpr u64 Stride = 164, Name = 0, Parent = 8, Transform = 12, InverseWorld = 80;
}
namespace transform {
inline constexpr u64 Flags = 0, Position = 4, Orientation = 16, ScaleShear = 32;
}
namespace vertex_data {
inline constexpr u64 Vertices = 0;
}
namespace topology {
inline constexpr u64 Groups = 0, Indices = 12, Indices16 = 24;
inline constexpr u64 GroupStride = 12;
} // namespace topology
namespace mesh {
inline constexpr u64 Name = 0, VertexData = 8, Topology = 28, MaterialBindings = 36, BoneBindings = 48,
                     ExtendedData = 60;
inline constexpr u64 BoneBindingStride = 44;
} // namespace mesh
namespace model {
inline constexpr u64 Name = 0, Skeleton = 8, InitialPlacement = 16, MeshBindings = 84, ExtendedData = 96;
}
namespace track_group {
inline constexpr u64 Name = 0, VectorTracks = 8, TransformTracks = 20, InitialPlacement = 56,
                     AccumulationFlags = 124, ExtendedData = 148;
}
namespace vector_track {
inline constexpr u64 Stride = 32, Name = 0, TrackKey = 8, Dimension = 12, Curve = 16;
}
namespace transform_track {
inline constexpr u64 Stride = 60, Name = 0, Flags = 8, Orientation = 12, Position = 28, ScaleShear = 44;
}
namespace animation {
inline constexpr u64 Name = 0, Duration = 8, TimeStep = 12, Oversampling = 16, TrackGroups = 20,
                     DefaultLoopCount = 32, Flags = 36, ExtendedData = 40;
}

/// `path|offset|kind|name|width`, depth first from the root type; `path=>target`
/// where a path reaches a type already listed.
inline constexpr const char* kExpected[] = {
    "root|0|2|ArtToolInfo|0",
    "root|8|2|ExporterInfo|0",
    "root|16|8|FromFileName|0",
    "root|24|4|Textures|0",
    "root|36|4|Materials|0",
    "root|48|4|Skeletons|0",
    "root|60|4|VertexDatas|0",
    "root|72|4|TriTopologies|0",
    "root|84|4|Meshes|0",
    "root|96|4|Models|0",
    "root|108|4|TrackGroups|0",
    "root|120|4|Animations|0",
    "root|132|5|ExtendedData|0",
    "root.ArtToolInfo|0|8|FromArtToolName|0",
    "root.ArtToolInfo|8|19|ArtToolMajorRevision|0",
    "root.ArtToolInfo|12|19|ArtToolMinorRevision|0",
    "root.ArtToolInfo|16|19|ArtToolPointerSize|0",
    "root.ArtToolInfo|20|10|UnitsPerMeter|0",
    "root.ArtToolInfo|24|10|Origin|3",
    "root.ArtToolInfo|36|10|RightVector|3",
    "root.ArtToolInfo|48|10|UpVector|3",
    "root.ArtToolInfo|60|10|BackVector|3",
    "root.ArtToolInfo|72|5|ExtendedData|0",
    "root.ExporterInfo|0|8|ExporterName|0",
    "root.ExporterInfo|8|19|ExporterMajorRevision|0",
    "root.ExporterInfo|12|19|ExporterMinorRevision|0",
    "root.ExporterInfo|16|19|ExporterCustomization|0",
    "root.ExporterInfo|20|19|ExporterBuildNumber|0",
    "root.ExporterInfo|24|5|ExtendedData|0",
    "root.Textures|0|8|FromFileName|0",
    "root.Textures|8|19|TextureType|0",
    "root.Textures|12|19|Width|0",
    "root.Textures|16|19|Height|0",
    "root.Textures|20|19|Encoding|0",
    "root.Textures|24|19|SubFormat|0",
    "root.Textures|28|1|Layout|0",
    "root.Textures|64|3|Images|0",
    "root.Textures|76|5|ExtendedData|0",
    "root.Textures.Layout|0|19|BytesPerPixel|0",
    "root.Textures.Layout|4|19|ShiftForComponent|4",
    "root.Textures.Layout|20|19|BitsForComponent|4",
    "root.Textures.Images|0|3|MIPLevels|0",
    "root.Textures.Images.MIPLevels|0|19|Stride|0",
    "root.Textures.Images.MIPLevels|4|3|PixelBytes|0",
    "root.Textures.Images.MIPLevels.PixelBytes|0|12|UInt8|0",
    "root.Materials|0|8|Name|0",
    "root.Materials|8|3|Maps|0",
    "root.Materials|20|2|Texture|0",
    "root.Materials|28|5|ExtendedData|0",
    "root.Materials.Maps|0|8|Usage|0",
    "root.Materials.Maps|8|2|Map|0",
    "root.Materials.Maps.Map=>root.Materials",
    "root.Materials.Texture=>root.Textures",
    "root.Skeletons|0|8|Name|0",
    "root.Skeletons|8|3|Bones|0",
    "root.Skeletons|20|19|LODType|0",
    "root.Skeletons|24|5|ExtendedData|0",
    "root.Skeletons.Bones|0|8|Name|0",
    "root.Skeletons.Bones|8|19|ParentIndex|0",
    "root.Skeletons.Bones|12|9|Transform|0",
    "root.Skeletons.Bones|80|10|InverseWorldTransform|16",
    "root.Skeletons.Bones|144|10|LODError|0",
    "root.Skeletons.Bones|148|5|ExtendedData|0",
    "root.VertexDatas|0|7|Vertices|0",
    "root.VertexDatas|20|3|VertexComponentNames|0",
    "root.VertexDatas|32|3|VertexAnnotationSets|0",
    "root.VertexDatas.VertexComponentNames|0|8|String|0",
    "root.VertexDatas.VertexAnnotationSets|0|8|Name|0",
    "root.VertexDatas.VertexAnnotationSets|8|7|VertexAnnotations|0",
    "root.VertexDatas.VertexAnnotationSets|28|19|IndicesMapFromVertexToAnnotation|0",
    "root.VertexDatas.VertexAnnotationSets|32|3|VertexAnnotationIndices|0",
    "root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices|0|19|Int32|0",
    "root.TriTopologies|0|3|Groups|0",
    "root.TriTopologies|12|3|Indices|0",
    "root.TriTopologies|24|3|Indices16|0",
    "root.TriTopologies|36|3|VertexToVertexMap|0",
    "root.TriTopologies|48|3|VertexToTriangleMap|0",
    "root.TriTopologies|60|3|SideToNeighborMap|0",
    "root.TriTopologies|72|3|PolygonIndexStarts|0",
    "root.TriTopologies|84|3|PolygonIndices|0",
    "root.TriTopologies|96|3|BonesForTriangle|0",
    "root.TriTopologies|108|3|TriangleToBoneIndices|0",
    "root.TriTopologies|120|3|TriAnnotationSets|0",
    "root.TriTopologies.Groups|0|19|MaterialIndex|0",
    "root.TriTopologies.Groups|4|19|TriFirst|0",
    "root.TriTopologies.Groups|8|19|TriCount|0",
    "root.TriTopologies.Indices=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.TriTopologies.Indices16|0|15|Int16|0",
    "root.TriTopologies.VertexToVertexMap=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.TriTopologies.VertexToTriangleMap=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.TriTopologies.SideToNeighborMap=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.TriTopologies.PolygonIndexStarts=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.TriTopologies.PolygonIndices=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.TriTopologies.BonesForTriangle=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.TriTopologies.TriangleToBoneIndices=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.TriTopologies.TriAnnotationSets|0|8|Name|0",
    "root.TriTopologies.TriAnnotationSets|8|7|TriAnnotations|0",
    "root.TriTopologies.TriAnnotationSets|28|19|IndicesMapFromTriToAnnotation|0",
    "root.TriTopologies.TriAnnotationSets|32|3|TriAnnotationIndices|0",
    "root.TriTopologies.TriAnnotationSets.TriAnnotationIndices=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.Meshes|0|8|Name|0",
    "root.Meshes|8|2|PrimaryVertexData|0",
    "root.Meshes|16|3|MorphTargets|0",
    "root.Meshes|28|2|PrimaryTopology|0",
    "root.Meshes|36|3|MaterialBindings|0",
    "root.Meshes|48|3|BoneBindings|0",
    "root.Meshes|60|5|ExtendedData|0",
    "root.Meshes.PrimaryVertexData=>root.VertexDatas",
    "root.Meshes.MorphTargets|0|8|ScalarName|0",
    "root.Meshes.MorphTargets|8|2|VertexData|0",
    "root.Meshes.MorphTargets|16|19|DataIsDeltas|0",
    "root.Meshes.MorphTargets.VertexData=>root.VertexDatas",
    "root.Meshes.PrimaryTopology=>root.TriTopologies",
    "root.Meshes.MaterialBindings|0|2|Material|0",
    "root.Meshes.MaterialBindings.Material=>root.Materials",
    "root.Meshes.BoneBindings|0|8|BoneName|0",
    "root.Meshes.BoneBindings|8|10|OBBMin|3",
    "root.Meshes.BoneBindings|20|10|OBBMax|3",
    "root.Meshes.BoneBindings|32|3|TriangleIndices|0",
    "root.Meshes.BoneBindings.TriangleIndices=>root.VertexDatas.VertexAnnotationSets.VertexAnnotationIndices",
    "root.Models|0|8|Name|0",
    "root.Models|8|2|Skeleton|0",
    "root.Models|16|9|InitialPlacement|0",
    "root.Models|84|3|MeshBindings|0",
    "root.Models|96|5|ExtendedData|0",
    "root.Models.Skeleton=>root.Skeletons",
    "root.Models.MeshBindings|0|2|Mesh|0",
    "root.Models.MeshBindings.Mesh=>root.Meshes",
    "root.TrackGroups|0|8|Name|0",
    "root.TrackGroups|8|3|VectorTracks|0",
    "root.TrackGroups|20|3|TransformTracks|0",
    "root.TrackGroups|32|3|TransformLODErrors|0",
    "root.TrackGroups|44|3|TextTracks|0",
    "root.TrackGroups|56|9|InitialPlacement|0",
    "root.TrackGroups|124|19|AccumulationFlags|0",
    "root.TrackGroups|128|10|LoopTranslation|3",
    "root.TrackGroups|140|2|PeriodicLoop|0",
    "root.TrackGroups|148|5|ExtendedData|0",
    "root.TrackGroups.VectorTracks|0|8|Name|0",
    "root.TrackGroups.VectorTracks|8|20|TrackKey|0",
    "root.TrackGroups.VectorTracks|12|19|Dimension|0",
    "root.TrackGroups.VectorTracks|16|1|ValueCurve|0",
    "root.TrackGroups.VectorTracks.ValueCurve|0|5|CurveData|0",
    "root.TrackGroups.TransformTracks|0|8|Name|0",
    "root.TrackGroups.TransformTracks|8|19|Flags|0",
    "root.TrackGroups.TransformTracks|12|1|OrientationCurve|0",
    "root.TrackGroups.TransformTracks|28|1|PositionCurve|0",
    "root.TrackGroups.TransformTracks|44|1|ScaleShearCurve|0",
    "root.TrackGroups.TransformTracks.OrientationCurve=>root.TrackGroups.VectorTracks.ValueCurve",
    "root.TrackGroups.TransformTracks.PositionCurve=>root.TrackGroups.VectorTracks.ValueCurve",
    "root.TrackGroups.TransformTracks.ScaleShearCurve=>root.TrackGroups.VectorTracks.ValueCurve",
    "root.TrackGroups.TransformLODErrors|0|10|Real32|0",
    "root.TrackGroups.TextTracks|0|8|Name|0",
    "root.TrackGroups.TextTracks|8|3|Entries|0",
    "root.TrackGroups.TextTracks.Entries|0|10|TimeStamp|0",
    "root.TrackGroups.TextTracks.Entries|4|8|Text|0",
    "root.TrackGroups.PeriodicLoop|0|10|Radius|0",
    "root.TrackGroups.PeriodicLoop|4|10|dAngle|0",
    "root.TrackGroups.PeriodicLoop|8|10|dZ|0",
    "root.TrackGroups.PeriodicLoop|12|10|BasisX|3",
    "root.TrackGroups.PeriodicLoop|24|10|BasisY|3",
    "root.TrackGroups.PeriodicLoop|36|10|Axis|3",
    "root.Animations|0|8|Name|0",
    "root.Animations|8|10|Duration|0",
    "root.Animations|12|10|TimeStep|0",
    "root.Animations|16|10|Oversampling|0",
    "root.Animations|20|4|TrackGroups|0",
    "root.Animations|32|19|DefaultLoopCount|0",
    "root.Animations|36|19|Flags|0",
    "root.Animations|40|5|ExtendedData|0",
    "root.Animations.TrackGroups=>root.TrackGroups",
};

} // namespace whiteout::models::d2r::detail::layout
