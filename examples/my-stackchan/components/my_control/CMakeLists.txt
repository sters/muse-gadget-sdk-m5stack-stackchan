# Commands only: the files under integration/ are compiled inside the SDK's
# control session. REQUIRES stackchan_body brings its commands and driver.
idf_component_register(
    INCLUDE_DIRS "integration"
    REQUIRES stackchan_body
)
