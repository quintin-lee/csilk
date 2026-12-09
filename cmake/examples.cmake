# cmake/examples.cmake — example executables

# example_server / example_app use the reflection JSON marshal API, which is a
# T2 openapi module (moved out of T1 Web Core at SOVERSION 5, sv5 C6d).
if(CSILK_ENABLE_OPENAPI)
  add_executable(example_server examples/basic/example_server.c)
  target_link_libraries(example_server csilk)
  configure_file(${CMAKE_CURRENT_SOURCE_DIR}/examples/advanced/config_multi.yaml ${CMAKE_CURRENT_BINARY_DIR}/config.yaml COPYONLY)

  add_executable(example_app examples/basic/example_app.c)
  target_link_libraries(example_app csilk)
endif()

# Minimal Hello World example — always built, core API only.
add_executable(example_hello examples/basic/example_hello.c)
target_link_libraries(example_hello csilk)

if(CSILK_ENABLE_DB)
  add_executable(example_db examples/database/example_db.c)
  target_link_libraries(example_db csilk)
endif()

if(CSILK_ENABLE_MQ)
  add_executable(example_ws_tls_mq examples/websocket/example_ws_tls_mq.c)
  target_link_libraries(example_ws_tls_mq csilk)
endif()

add_executable(example_websocket examples/websocket/example_websocket.c)
target_link_libraries(example_websocket csilk)

add_executable(example_sse examples/middleware/example_sse.c)
target_link_libraries(example_sse csilk)

add_executable(example_tls examples/advanced/example_tls.c)
target_link_libraries(example_tls csilk)

if(CSILK_ENABLE_DB)
  add_executable(example_custom_driver examples/advanced/example_custom_driver.c)
  target_link_libraries(example_custom_driver csilk)
endif()

# Context & REST API examples
add_executable(example_context_deep examples/basic/example_context_deep.c)
target_link_libraries(example_context_deep csilk)

add_executable(example_rest_api examples/basic/example_rest_api.c)
target_link_libraries(example_rest_api csilk)

# Middleware examples
if(CSILK_ENABLE_MIDDLEWARE)
  add_executable(example_security_stack examples/middleware/example_security_stack.c)
  target_link_libraries(example_security_stack csilk)
endif()

add_executable(example_hooks_request_id examples/middleware/example_hooks_request_id.c)
target_link_libraries(example_hooks_request_id csilk)

add_executable(example_form_security examples/middleware/example_form_security.c)
target_link_libraries(example_form_security csilk)

# Custom middleware example — demonstrates csilk_next(), csilk_is_aborted().
add_executable(example_custom_mw examples/middleware/example_custom_mw.c)
target_link_libraries(example_custom_mw csilk)

# File I/O example
add_executable(example_file_io examples/advanced/example_file_io.c)
target_link_libraries(example_file_io csilk)
