/* TX-only input handling, included inside the app event loop. */
            if(m->tx_menu) {
                if(m->contacts_open &&
                   (event.type == InputTypeShort || event.type == InputTypeRepeat)) {
                    if(event.key == InputKeyBack && event.type == InputTypeShort)
                        m->contacts_open = false;
                    else if(event.key == InputKeyUp && m->contact_row) {
                        --m->contact_row;
                        refresh_list = true;
                    } else if(event.key == InputKeyDown &&
                              m->contact_row + 1 < m->contact_count) {
                        ++m->contact_row;
                        refresh_list = true;
                    } else if(event.key == InputKeyOk && event.type == InputTypeShort &&
                              m->contact_valid) {
                        memcpy(a->tx_recipient, a->contact_cursor_key, 32);
                        unsigned shown = m->contact_row - m->contact_first;
                        memcpy(m->tx_contact, m->contact_names[shown], sizeof(m->tx_contact));
                        m->contacts_open = false;
                        a->draft[0] = 0;
                        compose = true;
                    }
                } else if(event.type == InputTypeShort) {
                    if(event.key == InputKeyBack) {
                        if(m->tx_busy || m->tx_pending)
                            m->tx_cancel = true;
                        else if(m->tx_review) {
                            m->tx_review = false;
                            compose = true;
                        } else
                            m->tx_menu = false;
                    } else if(!m->tx_busy && !m->tx_pending) {
                        if(!m->tx_review && event.key == InputKeyUp)
                            m->tx_row =
                                (m->tx_row + COUNT_OF(tx_actions) - 1) % COUNT_OF(tx_actions);
                        if(!m->tx_review && event.key == InputKeyDown)
                            m->tx_row = (m->tx_row + 1) % COUNT_OF(tx_actions);
                        if(event.key == InputKeyOk) {
                            LoraTxAction action = tx_actions[m->tx_row];
                            if(!m->tx_review && action == LoraTxMcDirect) {
                                m->contacts_open = true;
                                refresh_list = newest_contact = true;
                            } else if(!m->tx_review &&
                                      (action == LoraTxMcCompose || action == LoraTxMtCompose))
                                compose = true;
                            else {
                                m->tx_pending = true;
                                m->tx_review = false;
                            }
                            m->tx_cancel = false;
                            if(!m->contacts_open)
                                snprintf(m->tx_status, sizeof(m->tx_status), "Preparing...");
                        }
                    }
                }
            }