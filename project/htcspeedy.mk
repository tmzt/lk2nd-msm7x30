# top level project rules for the htcspeedy (HTC Speedy / MSM7x30) project
#
LOCAL_DIR := $(GET_LOCAL_DIR)

TARGET := htcspeedy

# Display (MDP4 + MDDI) bring-up reuses HBOOT's live panel and is still in
# progress; build display-off for now.
ENABLE_DISPLAY := 0

MODULES += app/aboot
