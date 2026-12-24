# Generate a test-only copy from the actual queue. Anchors must still match;
# changing the production algorithm requires reviewing the pause points.
file(READ "${INPUT}" source)
function(insert_hook anchor replacement)
    string(FIND "${source}" "${anchor}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "HazardQueue instrumentation anchor missing: ${anchor}")
    endif()
    string(REPLACE "${anchor}" "${replacement}" source "${source}")
    set(source "${source}" PARENT_SCOPE)
endfunction()

string(REPLACE "HazardQueue" "InstrumentedHazardQueue" source "${source}")
insert_hook("std::atomic<Node*> next_{nullptr};"
            "std::atomic<Node*> next_{nullptr};\n        ~Node() { queue_hooks::destroyed(this); }")
insert_hook("if(old_tail->next_.compare_exchange_strong(next,new_node))"
            "queue_hooks::before_link(old_tail,new_node);\n                if(old_tail->next_.compare_exchange_strong(next,new_node))")
insert_hook("// Try to update tail_"
            "queue_hooks::after_link(old_tail,new_node);\n                    // Try to update tail_")
insert_hook("            }\n            // Someone has pushed data -> Try to help change tail_"
            "                queue_hooks::link_failed();\n            }\n            // Someone has pushed data -> Try to help change tail_")
insert_hook("next_guard.publish(next);"
            "queue_hooks::before_next_publish(old_head,next);\n                next_guard.publish(next);")
insert_hook("if(old_head!=head_.load())\n                {"
            "if(old_head!=head_.load())\n                {\n                    queue_hooks::head_retry();")
insert_hook("if(head_.compare_exchange_strong(old_head,next))\n                    {"
            "if(head_.compare_exchange_strong(old_head,next))\n                    {\n                        queue_hooks::after_head(old_head,next);")
file(WRITE "${OUTPUT}" "${source}")
