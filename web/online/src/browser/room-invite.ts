/**
 * The room link: "Copy invite", a site button over the ONLINE screens while the player is in a room, copies a link that takes a friend
 * straight into that room, and a page opened with that link joins the room.
 *
 * The link is `<page>?invite=<room invite>&room=<room code>`. The room invite is an invite code the lobby makes for the asking member
 * (online/lib/server/invites.ts createRoomInvite: under the member's own invite, 32 uses, a day, live only while the member's invite
 * is): a friend without the site's invite cookie gets one from it through the usual ?invite= redemption (web/shell/shell.js
 * takeInvite). The 6-character room code alone never opens the invite gate. With a lobby that needs no invites the link is `?room=` only.
 */
import type { LobbyClient } from '../lobby-client.js';
import type { LobbyScreensHost } from '../screens-host.js';

interface SiteToasts {
  toast(kind: string, title: string, text: string, ms: number): void;
}
const site = () => (window as unknown as { RushSite?: SiteToasts }).RushSite;

/** The room code of the page's own link (`?room=`), taken off the address bar so that a reload does not join again; or null. */
export function takeRoomLink(): string | null {
  const url = new URL(location.href);
  const code = url.searchParams.get('room');
  if (code === null) return null;
  url.searchParams.delete('room');
  history.replaceState(null, '', url.href);
  return code.trim().toUpperCase() || null;
}

/** The link a friend opens: this page with the room invite (when there is one) and the room's code. */
export function roomLink(base: string, roomCode: string, invite: string | null): string {
  const url = new URL(base);
  url.search = '';
  url.hash = '';
  if (invite) url.searchParams.set('invite', invite);
  url.searchParams.set('room', roomCode);
  return url.href;
}

export class RoomInviteButton {
  private readonly button: HTMLButtonElement;
  private busy = false;
  /** The last link made (tests: window.rushOnline.inviteLink). */
  lastLink: string | null = null;

  constructor(
    private readonly host: LobbyScreensHost,
    private readonly client: LobbyClient,
    private readonly onScreens: () => boolean,
  ) {
    this.button = document.createElement('button');
    this.button.id = 'copy-invite';
    this.button.type = 'button';
    this.button.className = 'button';
    this.button.textContent = 'Copy invite';
    this.button.hidden = true;
    this.button.addEventListener('click', () => void this.copy());
    document.body.append(this.button);
  }

  /** Shown only while the player is in a room and the ONLINE screens have the page (not during a race). */
  update(): void {
    const show = this.host.state.room.in_room === 1 && this.onScreens();
    if (this.button.hidden === show) this.button.hidden = !show;
  }

  async copy(): Promise<string | null> {
    const roomId = this.host.roomId;
    if (!roomId || this.busy) return null;
    this.busy = true;
    try {
      const { roomCode, invite } = await this.client.roomInvite(roomId);
      const link = roomLink(location.href, roomCode, invite);
      this.lastLink = link;
      let copied = false;
      try {
        await navigator.clipboard.writeText(link);
        copied = true;
      } catch {
        /* no clipboard (permission, an insecure origin): the toast shows the link */
      }
      console.log(`[online] room link for ${roomCode} made${copied ? ' and copied' : ''}`);
      site()?.toast('info', copied ? 'Invite copied' : 'Invite link', copied ? `Send it to a friend to join room ${roomCode}.` : link, 6000);
      return link;
    } catch (e) {
      console.error('[online] room link failed: ' + String(e));
      site()?.toast('error', 'No invite link', 'The lobby could not make one. Try again in a moment.', 6000);
      return null;
    } finally {
      this.busy = false;
    }
  }
}
