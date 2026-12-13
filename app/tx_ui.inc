/* TX-only menu rendering, included inside draw(). */
    if(m->tx_menu) {
        canvas_set_font(canvas, FontSecondary);
        if(m->contacts_open) {
            char line[48];
            snprintf(line, sizeof(line), "MC contacts %u/%u", m->contact_count ? m->contact_row + 1 : 0,
                     m->contact_count);
            canvas_draw_str(canvas, 0, 8, line);
            canvas_draw_line(canvas, 0, 10, 127, 10);
            if(m->contacts_loading) canvas_draw_str(canvas, 0, 30, "Loading contacts...");
            else if(!m->contact_count) canvas_draw_str(canvas, 0, 30, "No saved adverts yet");
            for(unsigned i = 0; i < 4 && m->contact_first + i < m->contact_count; ++i) {
                snprintf(line, sizeof(line), "%c %.15s %02X%02X",
                         m->contact_first + i == m->contact_row ? '>' : ' ',
                         m->contact_names[i][0] ? m->contact_names[i] : "(invalid)",
                         m->contact_hashes[i][0], m->contact_hashes[i][1]);
                canvas_draw_str(canvas, 0, 21 + i * 10, line);
            }
            canvas_draw_str(canvas, 0, 64, "OK compose  Back: TX");
            return;
        }
        if(m->tx_review) {
            char heading[40];
            if(tx_actions[m->tx_row] == LoraTxMcDirect) {
                snprintf(heading, sizeof(heading), "To %.18s", m->tx_contact);
                canvas_draw_str(canvas, 0, 8, heading);
            } else canvas_draw_str(canvas, 0, 8, tx_names[m->tx_row]);
            char line[23];
            for(unsigned i = 0; i < 3; ++i) {
                size_t offset = i * 22, n = strlen(m->tx_preview);
                snprintf(line, sizeof(line), "%.22s", offset < n ? m->tx_preview + offset : "");
                canvas_draw_str(canvas, 0, 23 + i * 10, line);
            }
            canvas_draw_str(canvas, 0, 54,
                            tx_actions[m->tx_row] == LoraTxMcDirect ? "Private / Flood" :
                            m->flood ? "Route: Flood" : "Route: Local");
            canvas_draw_str(canvas, 0, 64, "OK send  Back edit");
            return;
        }
        canvas_draw_str(canvas, 0, 8, "Transmit / compose");
        char row[48];
        unsigned first = m->tx_row < 4 ? 0 : m->tx_row - 3;
        for(unsigned i = first; i < first + 4 && i < COUNT_OF(tx_actions); ++i) {
            snprintf(row, sizeof(row), "%c %s", m->tx_row == i ? '>' : ' ', tx_names[i]);
            canvas_draw_str(canvas, 0, 20 + (i - first) * 9, row);
        }
        canvas_draw_str(canvas, 0, 57, m->tx_status);
        canvas_draw_str(canvas, 0, 64, m->tx_busy ? "Back: cancel" : "Back: listening screen");
        return;
    }
