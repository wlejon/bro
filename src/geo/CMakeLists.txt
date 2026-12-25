# Maps: features, their files, geometry on the sphere and the plane, coordinate
# systems, projections and paths (bro.geo).
add_library(bro_geo STATIC
    features.cpp
    measure.cpp
    topology.cpp
    crs.cpp
    json.cpp
    text_formats.cpp
    shapefile.cpp
    flatgeobuf.cpp
    tiles.cpp
    overlay.cpp
    buffer.cpp
    surface.cpp
    predicates.cpp
    triangulate.cpp
    projection.cpp
    path.cpp
    globe.cpp
    labels.cpp
    tileset.cpp
    raster_io.cpp
    raster_ops.cpp
    terrain.cpp
    terrain_mesh.cpp
    osm.cpp
    nmea.cpp
    roads.cpp
    roads_contract.cpp
    roads_travel.cpp
    roads_match.cpp
    tours.cpp
)

target_include_directories(bro_geo PUBLIC ${bro_SOURCE_DIR}/src)
target_compile_features(bro_geo PUBLIC cxx_std_20)
# GeoTIFF is broimage's; miniz is for OpenStreetMap's blocks and TIFF tiles.
target_link_libraries(bro_geo PUBLIC bro_util PRIVATE broimage::broimage miniz)
# src/office's XML reader and archives (KML, GPX, .kmz and gzipped tiles): from
# its own library where there is one, else those files alone.
if(TARGET bro_office)
    target_link_libraries(bro_geo PUBLIC bro_office)
else()
    add_library(bro_geo_archive STATIC
        ../office/xml.cpp
        ../office/archive_io.cpp
        ../office/archive_zip.cpp
        ../office/archive_tar.cpp
    )
    target_include_directories(bro_geo_archive PUBLIC ${bro_SOURCE_DIR}/src)
    target_compile_features(bro_geo_archive PUBLIC cxx_std_20)
    target_link_libraries(bro_geo_archive PRIVATE miniz bro_util)
    if(MSVC)
        target_compile_options(bro_geo_archive PRIVATE /MP /permissive- /utf-8)
    endif()
    target_link_libraries(bro_geo PUBLIC bro_geo_archive)
endif()

if(MSVC)
    target_compile_options(bro_geo PRIVATE /MP /permissive- /utf-8)
else()
    # Its error terms are those of separate products and sums.
    set_source_files_properties(predicates.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()
