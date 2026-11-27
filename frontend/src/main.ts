/** Wire the socket, state, controls, UI, and animation loop to the page.
 * Return a shutdown function that stops drawing, detaches controls, and closes the socket.
 */
export declare function startClient(page: Document, url: string): () => void;
