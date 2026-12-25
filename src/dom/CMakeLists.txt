add_library(bro_dom STATIC document.cpp document_parse.cpp document_xml.cpp document_style.cpp document_validity.cpp document_gencontent.cpp document_cssom.cpp document_explain.cpp css_problems.cpp document_nodes.cpp document_top_layer.cpp node.cpp element.cpp element_dirty.cpp element_internals.cpp element_selectors.cpp element_geometry.cpp anchor_follow.cpp element_scroll.cpp scroll_motion.cpp element_serialize.cpp serialize.cpp text_node.cpp comment_node.cpp event.cpp event_target.cpp event_dispatch.cpp style_proxy.cpp shadow_root.cpp range.cpp selection.cpp accessibility.cpp highlight_registry.cpp declarative_shadow.cpp
    css_transitions.cpp css_animations.cpp css_easing.cpp css_interpolation.cpp
    css_transform_interpolation.cpp pseudo_id.cpp view_transition.cpp web_animations.cpp web_animations_effect.cpp
    web_animations_timeline.cpp animation_timeline.cpp motion_path.cpp css_motion_interpolation.cpp)
target_include_directories(bro_dom BEFORE PRIVATE "${BRO_FENCE_DOM_NO_LAYOUT}")
target_include_directories(bro_dom PUBLIC ${bro_SOURCE_DIR}/src)
# (bro_gfx: the outlines of offset-path.)
target_link_libraries(bro_dom PUBLIC htmlayout bro_gfx bro_util)
