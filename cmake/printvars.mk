# printvars.mk - prints the firmware Makefile's source and include lists, one
# variable per line as NAME=value. Used by cmake/MakeVars.cmake (mk_query):
#   make -C FIRMWARE -f Makefile -f printvars.mk APPPATH=apps/controller printvars
# Only variables are evaluated; no rule of the firmware Makefile runs.
PRINTVARS ?= C_FILES CPP_FILES APPC_FILES APPCPP_FILES TC_FILES TCPP_FILES \
	LC_FILES LCPP_FILES INC L_INC L_APP_INC CPPFLAGS CXXFLAGS
.PHONY: printvars
printvars:
	@$(foreach v,$(PRINTVARS),echo '$(v)=$(strip $($(v)))';)
