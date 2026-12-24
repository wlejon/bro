add_library(bro_dom STATIC document.cpp document_parse.cpp document_xml.cpp document_style.cpp document_validity.cpp document_gencontent.cpp document_cssom.cpp document_explain.cpp css_problems.cpp document_nodes.cpp document_top_layer.cpp node.cpp element.cpp element_dirty.cpp element_selectors.cpp element_geometry.cpp element_scroll.cpp scroll_motion.cpp element_serialize.cpp serialize.cpp text_node.cpp comment_node.cpp event.cpp event_target.cpp event_dispatch.cpp style_proxy.cpp shadow_root.cpp range.cpp selection.cpp accessibility.cpp
    css_transitions.cpp css_animations.cpp css_easing.cpp css_interpolation.cpp
    css_transform_interpolation.cpp web_animations.cpp web_animations_effect.cpp)
target_include_directories(bro_dom BEFORE PRIVATE "${BRO_FENCE_DOM_NO_LAYOUT}")
target_include_directories(bro_dom PUBLIC ${bro_SOURCE_DIR}/src)
target_link_libraries(bro_dom PUBLIC htmlayout bro_util)
