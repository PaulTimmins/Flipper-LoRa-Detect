CC ?= cc
CFLAGS ?= -O2 -std=c11 -Wall -Wextra -Werror -pedantic
LDLIBS = -lm

all: host_detect test_detector host_payload test_payload test_report test_protocol test_capture test_channel_catalog test_node_cache test_node_index test_decode_policy test_edge_correlate
host_detect: host_detect.c ../app/detector.c ../app/detector.h
	$(CC) $(CFLAGS) host_detect.c ../app/detector.c $(LDLIBS) -o $@
test_detector: test_detector.c ../app/detector.c ../app/detector.h
	$(CC) $(CFLAGS) test_detector.c ../app/detector.c $(LDLIBS) -o $@
host_payload: ../app/protocol.c ../app/mc_public.c ../app/identity_name.c host_payload.c ../app/payload.c ../app/payload.h ../app/edge_correlate.c ../app/edge_correlate.h ../app/detector.c ../app/detector.h
	$(CC) $(CFLAGS) host_payload.c ../app/payload.c ../app/edge_correlate.c ../app/protocol.c ../app/mc_public.c ../app/identity_name.c ../app/detector.c $(LDLIBS) -o $@
test_payload: ../app/protocol.c ../app/mc_public.c ../app/identity_name.c test_payload.c ../app/payload.c ../app/payload.h ../app/edge_correlate.c ../app/edge_correlate.h
	$(CC) $(CFLAGS) test_payload.c ../app/payload.c ../app/edge_correlate.c ../app/protocol.c ../app/mc_public.c ../app/identity_name.c $(LDLIBS) -o $@
test_report: test_report.c ../app/report.c ../app/report.h ../app/payload.h
	$(CC) $(CFLAGS) test_report.c ../app/report.c -o $@
test_protocol: test_protocol.c public_chat_vectors.h ../app/protocol.c ../app/mc_public.c ../app/identity_name.c ../app/payload.c ../app/edge_correlate.c
	$(CC) $(CFLAGS) test_protocol.c ../app/protocol.c ../app/mc_public.c ../app/identity_name.c ../app/payload.c ../app/edge_correlate.c $(LDLIBS) -o $@
test_capture: test_capture.c ../app/capture_codec.h
	$(CC) $(CFLAGS) test_capture.c -o $@
test_channel_catalog: test_channel_catalog.c ../app/channel_catalog.c ../app/channel_catalog.h ../catalog/channels.bin ../app/protocol.c ../app/mc_public.c ../app/payload.c ../app/edge_correlate.c
	$(CC) $(CFLAGS) test_channel_catalog.c ../app/channel_catalog.c ../app/protocol.c ../app/mc_public.c ../app/payload.c ../app/edge_correlate.c ../app/identity_name.c $(LDLIBS) -o $@
test_node_cache: test_node_cache.c ../app/node_cache.c ../app/node_cache.h ../app/payload.h
	$(CC) $(CFLAGS) test_node_cache.c ../app/node_cache.c -o $@
test_node_index: test_node_index.c ../app/node_index.c ../app/node_index.h
	$(CC) $(CFLAGS) test_node_index.c ../app/node_index.c -o $@
test_decode_policy: test_decode_policy.c ../app/decode_policy.c ../app/decode_policy.h
	$(CC) $(CFLAGS) test_decode_policy.c ../app/decode_policy.c -o $@
test_edge_correlate: test_edge_correlate.c ../app/edge_correlate.c ../app/edge_correlate.h
	$(CC) $(CFLAGS) test_edge_correlate.c ../app/edge_correlate.c -o $@
check: all
	./test_edge_correlate
	./test_capture
	./test_channel_catalog
	./test_node_cache
	./test_node_index
	./test_decode_policy
	./test_detector
	./test_payload
	./test_report
	./test_protocol
	python3 check_captures.py
	python3 check_payload.py
	python3 check_transmit.py
	python3 check_identity.py
	python3 check_mc_private.py
clean:
	rm -f host_detect test_detector host_payload test_payload test_report test_protocol test_capture test_channel_catalog test_node_cache test_node_index test_decode_policy test_edge_correlate
.PHONY: all check clean
