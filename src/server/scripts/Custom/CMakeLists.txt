set(scripts_STAT_SRCS
  ${scripts_STAT_SRCS}
  ${AC_SCRIPTS_DIR}/Custom/custom_mage_script.cpp
  ${AC_SCRIPTS_DIR}/Custom/custom_common_script.cpp 
  
)

AC_ADD_SCRIPT_LOADER("Custom" custom_script_loader.h")

message("  -> Prepared: My custom scripts")
