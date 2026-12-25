add_library(bro_dom STATIC document.cpp document_parse.cpp document_xml.cpp document_style.cpp document_validity.cpp document_gencontent.cpp document_cssom.cpp document_explain.cpp css_problems.cpp document_nodes.cpp document_top_layer.cpp node.cpp element.cpp element_dirty.cpp element_pseudo.cpp element_internals.cpp control_state.cpp form_owner.cpp selected_content.cpp element_selectors.cpp element_geometry.cpp sticky_position.cpp offset_geometry.cpp anchor_follow.cpp element_scroll.cpp element_state.cpp scroll_motion.cpp element_serialize.cpp serialize.cpp text_node.cpp comment_node.cpp event.cpp event_target.cpp event_dispatch.cpp style_proxy.cpp shadow_root.cpp shadow_slots.cpp range.cpp insertion.cpp namespaced_attributes.cpp pseudo_attributes.cpp node_iterator.cpp selection.cpp accessibility.cpp math_text.cpp highlight_registry.cpp declarative_shadow.cpp custom_registry.cpp image_choice.cpp embedded_content.cpp details_group.cpp paged_content.cpp
    css_transitions.cpp transition_values.cpp css_animations.cpp css_easing.cpp css_interpolation.cpp
    css_transform_lists.cpp css_transform_matrix.cpp length_sum.cpp pseudo_id.cpp view_transition.cpp web_animations.cpp web_animations_effect.cpp
    web_animations_playback.cpp web_animations_timeline.cpp animation_timeline.cpp timeline_geometry.cpp motion_path.cpp css_motion_interpolation.cpp css_grid_interpolation.cpp value_composition.cpp
    svg_animation.cpp svg_animation_effect.cpp svg_animation_timing.cpp svg_animation_values.cpp)
target_include_directories(bro_dom BEFORE PRIVATE "${BRO_FENCE_DOM_NO_LAYOUT}")
target_include_directories(bro_dom PUBLIC ${bro_SOURCE_DIR}/src)
# (bro_gfx: the outlines of offset-path.)
target_link_libraries(bro_dom PUBLIC htmlayout bro_gfx bro_util)
